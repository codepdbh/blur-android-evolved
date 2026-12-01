#pragma once
#include <cstdio>
#include <dirent.h>
#include <sys/stat.h>
#include <string>
#include <stdexcept>
#include <android/log.h>

constexpr const char* kGameRoot = "/storage/emulated/0/blur";
inline void checkGameData() {
    const std::string root(kGameRoot);
    FILE* exe = std::fopen((root + "/Blur.exe").c_str(), "rb");
    if (!exe) throw std::runtime_error("Cannot read Internal storage/blur/Blur.exe; check files and storage permission");
    unsigned char magic[2]{};
    const size_t read = std::fread(magic, 1, 2, exe);
    std::fclose(exe);
    struct stat info{};
    // The PC Blur.exe the lifted code was generated from (28,898,304 bytes);
    // the loader checks its PE layout in detail (guest_runtime.cpp).
    if (read != 2 || magic[0] != 'M' || magic[1] != 'Z' ||
        stat((root + "/Blur.exe").c_str(), &info) || info.st_size != 28898304)
        throw std::runtime_error("Blur.exe does not match the expected PC executable (size/header)");
    // Blur's data folders: the .pak archives live under cache/ and levels/.
    for (const char* name : {"UI", "cache", "levels"}) {
        const auto path = root + "/" + name;
        DIR* dir = opendir(path.c_str());
        if (!dir) throw std::runtime_error("Cannot read game directory: " + path);
        unsigned files = 0;
        while (auto* entry = readdir(dir)) if (entry->d_name[0] != '.') ++files;
        closedir(dir);
        if (!files) throw std::runtime_error("Empty game directory: " + path);
        __android_log_print(ANDROID_LOG_INFO, "BLUR", "Data directory %s: %u entries", name, files);
    }
    __android_log_print(ANDROID_LOG_INFO, "BLUR", "Game data readable at %s; executable header/size OK (guest not running)", kGameRoot);
}
