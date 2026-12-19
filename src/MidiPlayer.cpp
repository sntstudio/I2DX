#include "Dx11library/MidiPlayer.hpp"

#include "Dx11Internal.hpp"

#include <atomic>
#include <mmsystem.h>
#include <stdio.h>
#include <wchar.h>

#pragma comment(lib, "winmm.lib")

namespace library {

namespace {
std::atomic<unsigned int> g_midiInstanceCounter(0);
}

MidiPlayer::MidiPlayer()
    : volume_(1.0f), loop_(false), paused_(false)
{
}

MidiPlayer::~MidiPlayer()
{
    Release();
}

bool MidiPlayer::LoadFile(const wchar_t *path)
{
    if (!path || path[0] == L'\0' || wcschr(path, L'"') != 0) return false;
    std::wstring pathCopy = path;

    Release();

    const unsigned int id = ++g_midiInstanceCounter;
    alias_ = L"Dx11libraryMidi_" + std::to_wstring(GetCurrentProcessId()) + L"_" + std::to_wstring(id);

    std::wstring command = L"open \"" + pathCopy + L"\" type sequencer alias " + alias_;
    MCIERROR err = mciSendStringW(command.c_str(), 0, 0, 0);
    if (err != 0) {
        command = L"open \"" + pathCopy + L"\" alias " + alias_;
        err = mciSendStringW(command.c_str(), 0, 0, 0);
    }

    if (err != 0) {
        alias_.clear();
        return false;
    }

    SetVolume(volume_);
    return true;
}

bool MidiPlayer::LoadFile(const char *path)
{
    if (!path || path[0] == '\0') return false;
    const int length = MultiByteToWideChar(CP_ACP, 0, path, -1, 0, 0);
    if (length <= 1) return false;
    std::wstring wpath(static_cast<size_t>(length), L'\0');
    if (MultiByteToWideChar(CP_ACP, 0, path, -1, &wpath[0], length) <= 0) return false;
    wpath.resize(static_cast<size_t>(length - 1));
    return LoadFile(wpath.c_str());
}

bool MidiPlayer::LoadMemory(const void *data, unsigned int size)
{
    Release();
    if (!data || size == 0) return false;

    const DWORD tempLen = GetTempPathW(0, 0);
    if (tempLen == 0) return false;
    std::wstring tempDir(static_cast<size_t>(tempLen), L'\0');
    const DWORD writtenLen = GetTempPathW(tempLen, &tempDir[0]);
    if (writtenLen == 0 || writtenLen >= tempLen) return false;
    tempDir.resize(static_cast<size_t>(writtenLen));

    const unsigned int id = ++g_midiInstanceCounter;
    const std::wstring tempFile = tempDir + L"Dx11libraryMidi_" +
                                  std::to_wstring(GetCurrentProcessId()) + L"_" +
                                  std::to_wstring(id) + L".mid";

    FILE *f = 0;
    if (_wfopen_s(&f, tempFile.c_str(), L"wb") != 0 || !f) {
        return false;
    }

    const bool written = (fwrite(data, 1, size, f) == size);
    const bool closed = (fclose(f) == 0);

    if (!written || !closed) {
        DeleteFileW(tempFile.c_str());
        return false;
    }

    if (!LoadFile(tempFile.c_str())) {
        DeleteFileW(tempFile.c_str());
        return false;
    }

    tempFilePath_ = tempFile;
    return true;
}

void MidiPlayer::Release()
{
    Stop();
    if (!alias_.empty()) {
        mciSendStringW((L"close " + alias_).c_str(), 0, 0, 0);
        alias_.clear();
    }

    if (!tempFilePath_.empty()) {
        DeleteFileW(tempFilePath_.c_str());
        tempFilePath_.clear();
    }

    paused_ = false;
    loop_ = false;
}

bool MidiPlayer::Play(bool loop)
{
    if (alias_.empty()) return false;

    const std::wstring seekCmd = L"seek " + alias_ + L" to start";
    mciSendStringW(seekCmd.c_str(), 0, 0, 0);

    const std::wstring playCmd = L"play " + alias_;
    const MCIERROR err = mciSendStringW(playCmd.c_str(), 0, 0, 0);
    if (err != 0) return false;

    loop_ = loop;
    paused_ = false;
    return true;
}

void MidiPlayer::Stop()
{
    loop_ = false;
    paused_ = false;
    if (alias_.empty()) return;

    const std::wstring stopCmd = L"stop " + alias_;
    mciSendStringW(stopCmd.c_str(), 0, 0, 0);

    const std::wstring seekCmd = L"seek " + alias_ + L" to start";
    mciSendStringW(seekCmd.c_str(), 0, 0, 0);
}

void MidiPlayer::Pause()
{
    if (alias_.empty() || !IsPlaying()) return;

    const std::wstring pauseCmd = L"pause " + alias_;
    if (mciSendStringW(pauseCmd.c_str(), 0, 0, 0) == 0) {
        paused_ = true;
    }
}

void MidiPlayer::Resume()
{
    if (alias_.empty() || !paused_) return;

    const std::wstring resumeCmd = L"resume " + alias_;
    if (mciSendStringW(resumeCmd.c_str(), 0, 0, 0) == 0) {
        paused_ = false;
    }
}

void MidiPlayer::SetVolume(float volume)
{
    volume_ = detail::ClampUnit(volume);

    if (!alias_.empty()) {
        const int mciVol = static_cast<int>(volume_ * 1000.0f);
        const std::wstring command = L"setaudio " + alias_ + L" volume to " + std::to_wstring(mciVol);
        mciSendStringW(command.c_str(), 0, 0, 0);
    }

    const DWORD midiVol = static_cast<DWORD>(volume_ * 0xFFFF);
    midiOutSetVolume(0, MAKELONG(midiVol, midiVol));
}

bool MidiPlayer::IsPlaying() const
{
    if (alias_.empty()) return false;

    wchar_t returnString[128] = {};
    const std::wstring command = L"status " + alias_ + L" mode";

    if (mciSendStringW(command.c_str(), returnString, ARRAYSIZE(returnString), 0) == 0) {
        return (wcsstr(returnString, L"playing") != 0);
    }

    return false;
}

void MidiPlayer::Update()
{
    if (!alias_.empty() && loop_ && !paused_) {
        if (!IsPlaying()) {
            Play(true);
        }
    }
}

} // namespace library
