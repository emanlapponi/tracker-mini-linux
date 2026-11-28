// POSIX-backed FileSystem (root = the SD/ folder), mirroring the FatFs-based
// IMX implementation's contracts (platforms/imx/source/FileSystemImpl.cpp and
// platforms/imx/sdmmc/sd/SD.cpp): case-insensitive names, hidden = leading '.',
// enableFastSeek always false (core then streams via plain seek/read).
#pragma once

#include <functional>
#include <string>
#include <vector>

#include "Platform.h"

struct FsFile;

class FileSystemLinux : public FileSystem
{
  public:
    FileSystemLinux(std::string sdRoot);

    bool isSdCardInserted() override { return true; }
    void setMountEventCallback(CardStateChangeCallback funct) override;
    bool remount() override { return true; }
    void update() {}

    bool exists(const char* path) override;
    bool rename(const char* oldPath, const char* newPath) override;
    bool mkdir(uint8_t hidden, const char* path, bool pFlag = true) override;
    bool remove(const char* path) override;
    bool removeDirWithFiles(const char* path) override;
    bool removeOnlyDirFiles(const char* path) override;

    size_t getFileSize(const char* path) override;
    size_t getFileSize(FileHandle fileHandle) override;
    size_t getFileAvailable(FileHandle fileHandle) override;

    std::tuple<bool, FileHandle> openFile(const char* filepath,
                                          FileOpenMode openMode = kRead,
                                          FileHandle* fileHandle = nullptr) override;
    int32_t readFile(void* destBuf, size_t bufLen, FileHandle file) override;
    int32_t writeFile(const void* data, size_t dataSize, FileHandle fileHandle) override;
    bool seekFileCur(int offset, FileHandle fileHandle) override;
    bool seekFile(uint32_t pos, FileHandle fileHandle) override;
    void closeFile(FileHandle file, bool deleteOnClose = true) override;
    void endFile(FileHandle fileHandle) override;
    bool isFileOpen(FileHandle fileHandle) override;
    bool enableFastSeek(FileHandle, uint32_t*, uint32_t, uint32_t*, uint32_t*) override
    {
        return false;
    }
    bool readSectorsAsync(uint8_t*, uint32_t, uint32_t) override { return false; }
    bool pollAsyncRead(bool* outSuccess = nullptr) override;
    bool waitAsyncRead() override { return true; }
    bool isAsyncReadBusy() override { return false; }

    int createInstrumentsList(const char* path, char** list, uint8_t list_length,
                              uint32_t* sizeOut) override;
    int countContainedFiles(const char* path) override;
    int createFilesList(const char* path, uint8_t start_line, char** list, uint8_t list_length,
                        uint16_t max_used_memory,
                        enListFileFilter filter = enListFileFilter_all) override;
    void listDirContents(const char* dirpath, DirContentType contentType,
                         std::function<bool(const char* name)> nameFilter, char* namesBuffer,
                         int namesBufferSize, int maxNameLen, int& outNamesCount,
                         char** fileList) override;
    int readNbFiles(const char* romPath) override;

    bool nesDir_open(const char* path) override;
    bool nesDir_readItem(char* path, uint8_t* isDir, uint8_t* isHid, uint32_t* size) override;
    void nesDir_close() override;

    // path helpers (public for the ConfigManager glue)
    std::string resolve(const char* path, bool forCreate) const; // "" when unresolvable

    struct DirEntry
    {
        std::string name;
        bool isDir;
    };

  private:
    static bool existsExact(const std::string& absPath);
    std::string findEntry(const std::string& dirAbs, const std::string& name) const;
    std::vector<DirEntry> readDir(const std::string& dirAbs) const;
    bool filterFileEntry(const DirEntry& entry, enListFileFilter filter) const;
    CardStateChangeCallback mountCallback = nullptr;
    std::string root;
    struct NesIter
    {
        std::vector<DirEntry> entries;
        std::vector<size_t> sizes;
        size_t pos = 0;
    } nes;
};
