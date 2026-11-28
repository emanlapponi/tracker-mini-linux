#include "fs.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>

#include <dirent.h>
#include <filesystem>
#include <sys/stat.h>
#include <unistd.h>

#include "util_string.h" // polystrncpy / compareStrings (core)

struct FsFile
{
    FILE* fp = nullptr;
    std::string absPath;

    bool isOpen() const { return fp != nullptr; }
    size_t size() const
    {
        struct stat st {};
        if (fp == nullptr || fstat(fileno(fp), &st) != 0)
            return 0;
        return static_cast<size_t>(st.st_size);
    }
};

namespace
{
constexpr int kMaxFatPath = 253; // FatFs FF_MAX_PATH guard used by the IMX listings

bool nameStartsWithHidden(const std::string& name) { return !name.empty() && name[0] == '.'; }
bool isMacMetaFile(const std::string& name) { return name.size() > 1 && name[0] == '.' && name[1] == '_'; }
bool isMacMetaFolder(const std::string& name) { return name == "__MACOSX"; }

bool endsWithCI(const std::string& name, const char* suffix)
{
    const size_t n = strlen(suffix);
    if (name.size() < n)
        return false;
    for (size_t i = 0; i < n; ++i)
    {
        if (tolower(name[name.size() - n + i]) != tolower(suffix[i]))
            return false;
    }
    return true;
}

bool hasExtCI(const std::string& name, const char* extWithDot)
{
    return name.size() >= strlen(extWithDot) + 1 && endsWithCI(name, extWithDot);
}
} // namespace

FileSystemLinux::FileSystemLinux(std::string sdRoot) : root(std::move(sdRoot)) {}

void FileSystemLinux::setMountEventCallback(CardStateChangeCallback funct) { mountCallback = funct; }

bool FileSystemLinux::existsExact(const std::string& absPath)
{
    struct stat st {};
    return stat(absPath.c_str(), &st) == 0;
}

std::string FileSystemLinux::findEntry(const std::string& dirAbs, const std::string& name) const
{
    DIR* dir = opendir(dirAbs.c_str());
    if (dir == nullptr)
        return "";
    std::string exact, ci;
    dirent* e;
    while ((e = readdir(dir)) != nullptr)
    {
        const std::string entryName = e->d_name;
        if (entryName == name)
        {
            exact = entryName;
            break;
        }
        if (ci.empty() && strcasecmp(entryName.c_str(), name.c_str()) == 0)
            ci = entryName;
    }
    closedir(dir);
    if (!exact.empty())
        return exact;
    return ci;
}

// Mirrors FatFs case-insensitive lookup. Returns absolute path, or "" when the
// path (or its parent for forCreate) does not resolve.
std::string FileSystemLinux::resolve(const char* path, bool forCreate) const
{
    std::string rel = path != nullptr ? path : "";
    std::vector<std::string> segs;
    size_t start = 0;
    for (;;)
    {
        size_t slash = rel.find('/', start);
        std::string seg = rel.substr(start, slash == std::string::npos ? std::string::npos : slash - start);
        if (!seg.empty())
            segs.push_back(seg);
        if (slash == std::string::npos)
            break;
        start = slash + 1;
    }

    std::string cur = root;
    for (size_t i = 0; i < segs.size(); ++i)
    {
        const bool last = (i + 1 == segs.size());
        std::string cand = cur + "/" + segs[i];
        if (existsExact(cand))
        {
            cur = cand;
            continue;
        }
        std::string match = findEntry(cur, segs[i]);
        if (!match.empty())
        {
            cur = cur + "/" + match;
            continue;
        }
        if (last && forCreate)
            return cand; // create under existing parent (cur)
        return "";
    }
    return cur;
}

std::vector<FileSystemLinux::DirEntry> FileSystemLinux::readDir(const std::string& dirAbs) const
{
    std::vector<DirEntry> out;
    DIR* dir = opendir(dirAbs.c_str());
    if (dir == nullptr)
        return out;
    dirent* e;
    while ((e = readdir(dir)) != nullptr)
    {
        const std::string name = e->d_name;
        if (name == "." || name == "..")
            continue;
        out.push_back({name, e->d_type == DT_DIR});
    }
    closedir(dir);
    return out;
}

bool FileSystemLinux::filterFileEntry(const DirEntry& entry, enListFileFilter filter) const
{
    if (nameStartsWithHidden(entry.name)) // FatFs AM_HID equivalent
        return false;
    if (entry.isDir && filter != enListFileFilter_folder && filter != enListFileFilter_all)
        return false;

    switch (filter)
    {
        case enListFileFilter_all:
            return true;
        case enListFileFilter_folder:
            return entry.isDir && !isMacMetaFolder(entry.name);
        case enListFileFilter_wave:
        case enListFileFilter_wave_inst:
            if (!hasExtCI(entry.name, ".wav") &&
                !(filter == enListFileFilter_wave_inst && hasExtCI(entry.name, ".pti")))
                return false;
            if (entry.name.size() > kMaxFatPath)
                return false;
            return !isMacMetaFile(entry.name);
        case enListFileFilter_firmware:
        {
#ifdef TRACKER_MINI
            constexpr char kPrefix[] = "TrackerMini";
#else
            constexpr char kPrefix[] = "TrackerPlus";
#endif
            // exact IMX rules: >= 15 chars, ends ".ptf" lowercase, starts with prefix
            if (entry.name.size() < strlen(kPrefix) + 4)
                return false;
            if (entry.name.size() < 4 || entry.name.compare(entry.name.size() - 4, 4, ".ptf") != 0)
                return false;
            if (entry.name.compare(0, strlen(kPrefix), kPrefix) != 0)
                return false;
            return !isMacMetaFile(entry.name);
        }
        case enListFileFilter_mod:
        {
            std::string low = entry.name;
            std::transform(low.begin(), low.end(), low.begin(), [](unsigned char c) { return tolower(c); });
            return low.find(".mod") != std::string::npos || low.find(".it") != std::string::npos;
        }
    }
    return false;
}

bool FileSystemLinux::exists(const char* path)
{
    return !resolve(path, false).empty();
}

bool FileSystemLinux::rename(const char* oldPath, const char* newPath)
{
    const std::string from = resolve(oldPath, false);
    const std::string to = resolve(newPath, true);
    if (from.empty() || to.empty())
        return false;
    if (existsExact(to)) // f_rename fails when the target exists
        return false;
    return ::rename(from.c_str(), to.c_str()) == 0;
}

bool FileSystemLinux::mkdir(uint8_t hidden, const char* path, bool pFlag)
{
    (void)hidden; // no FAT attributes on host; hidden dirs are dot-prefixed by name
    std::string rel = path != nullptr ? path : "";
    std::string cur = root;
    size_t start = rel[0] == '/' ? 1 : 0;
    bool created = false;
    for (;;)
    {
        size_t slash = rel.find('/', start);
        std::string seg = rel.substr(start, slash == std::string::npos ? std::string::npos : slash - start);
        if (!seg.empty())
        {
            std::string existing = findEntry(cur, seg);
            cur += "/" + (existing.empty() ? seg : existing);
            if (existing.empty())
            {
                if (!pFlag)
                    return ::mkdir(cur.c_str(), 0755) == 0;
                if (::mkdir(cur.c_str(), 0755) != 0 && !existsExact(cur.c_str()))
                    return false;
                created = true;
            }
        }
        if (slash == std::string::npos)
            break;
        start = slash + 1;
    }
    return created;
}

bool FileSystemLinux::remove(const char* path)
{
    const std::string abs = resolve(path, false);
    if (abs.empty())
        return false;
    struct stat st {};
    if (stat(abs.c_str(), &st) != 0)
        return false;
    if (S_ISDIR(st.st_mode))
        return ::rmdir(abs.c_str()) == 0; // fails when non-empty, like f_unlink
    return ::unlink(abs.c_str()) == 0;
}

bool FileSystemLinux::removeDirWithFiles(const char* path)
{
    const std::string abs = resolve(path, false);
    if (abs.empty())
        return false;
    std::error_code ec;
    std::filesystem::remove_all(abs, ec);
    return !ec;
}

bool FileSystemLinux::removeOnlyDirFiles(const char* path)
{
    const std::string abs = resolve(path, false);
    if (abs.empty())
        return false;
    for (const auto& entry : readDir(abs))
    {
        if (entry.isDir)
            continue;
        ::unlink((abs + "/" + entry.name).c_str());
    }
    return true;
}

size_t FileSystemLinux::getFileSize(const char* path)
{
    const std::string abs = resolve(path, false);
    struct stat st {};
    if (abs.empty() || stat(abs.c_str(), &st) != 0 || S_ISDIR(st.st_mode))
        return 0;
    return static_cast<size_t>(st.st_size);
}

size_t FileSystemLinux::getFileSize(FileHandle fileHandle)
{
    auto* file = static_cast<FsFile*>(fileHandle);
    return file != nullptr && file->isOpen() ? file->size() : 0;
}

size_t FileSystemLinux::getFileAvailable(FileHandle fileHandle)
{
    auto* file = static_cast<FsFile*>(fileHandle);
    if (file == nullptr || !file->isOpen())
        return 0;
    const long tell = ftell(file->fp);
    return tell < 0 ? 0 : file->size() - static_cast<size_t>(tell);
}

std::tuple<bool, FileSystem::FileHandle> FileSystemLinux::openFile(const char* filepath,
                                                                   FileOpenMode openMode,
                                                                   FileHandle* fileHandle)
{
    FsFile* file = nullptr;
    if (fileHandle == nullptr)
    {
        file = new FsFile();
    }
    else
    {
        if (*fileHandle == nullptr)
        {
            file = new FsFile();
            *fileHandle = file;
        }
        else
        {
            file = static_cast<FsFile*>(*fileHandle);
        }
    }
    if (file == nullptr)
        return {false, nullptr};

    const bool forWrite = openMode != kRead;
    const std::string abs = resolve(filepath, forWrite);
    bool isOpen = false;
    file->absPath = abs;
    if (!abs.empty())
    {
        const char* mode = "rb";
        switch (openMode)
        {
            case kWriteOpen:
                mode = existsExact(abs.c_str()) ? "rb+" : "wb+"; // FA_OPEN_ALWAYS
                break;
            case kWriteAppend:
                mode = existsExact(abs.c_str()) ? "rb+" : "wb+"; // FA_OPEN_APPEND (seek below)
                break;
            case kWriteCreateNew:
                mode = "wb+"; // FA_CREATE_ALWAYS: truncate
                break;
            default:
                break;
        }
        FILE* fp = fopen(abs.c_str(), mode);
        if (fp != nullptr)
        {
            struct stat st {};
            if (fstat(fileno(fp), &st) == 0 && S_ISDIR(st.st_mode))
            {
                fclose(fp); // FatFs cannot open a directory as a file
            }
            else
            {
                file->fp = fp;
                if (openMode == kWriteAppend)
                    fseek(fp, 0, SEEK_END);
                isOpen = true;
            }
        }
    }
    if (!isOpen && fileHandle == nullptr)
    {
        delete file;
        file = nullptr;
    }
    return {isOpen, file};
}

int32_t FileSystemLinux::readFile(void* destBuf, size_t bufLen, FileHandle fileHandle)
{
    auto* file = static_cast<FsFile*>(fileHandle);
    if (file == nullptr || !file->isOpen())
        return -1;
    return static_cast<int32_t>(fread(destBuf, 1, bufLen, file->fp));
}

int32_t FileSystemLinux::writeFile(const void* data, size_t dataSize, FileHandle fileHandle)
{
    auto* file = static_cast<FsFile*>(fileHandle);
    if (file == nullptr || !file->isOpen())
        return -1;
    return static_cast<int32_t>(fwrite(data, 1, dataSize, file->fp));
}

bool FileSystemLinux::seekFileCur(int offset, FileHandle fileHandle)
{
    if (offset == 0)
        return true;
    auto* file = static_cast<FsFile*>(fileHandle);
    return file != nullptr && file->isOpen() && fseek(file->fp, offset, SEEK_CUR) == 0;
}

bool FileSystemLinux::seekFile(uint32_t pos, FileHandle fileHandle)
{
    auto* file = static_cast<FsFile*>(fileHandle);
    return file != nullptr && file->isOpen() && fseek(file->fp, static_cast<long>(pos), SEEK_SET) == 0;
}

void FileSystemLinux::closeFile(FileHandle fileHandle, bool deleteOnClose)
{
    if (fileHandle == nullptr)
        return;
    auto* file = static_cast<FsFile*>(fileHandle);
    if (file->fp != nullptr)
    {
        fclose(file->fp);
        file->fp = nullptr;
    }
    if (deleteOnClose)
        delete file;
}

void FileSystemLinux::endFile(FileHandle fileHandle)
{
    auto* file = static_cast<FsFile*>(fileHandle);
    if (file == nullptr || !file->isOpen())
        return;
    fflush(file->fp);
    ftruncate(fileno(file->fp), ftell(file->fp)); // f_truncate at current position
}

bool FileSystemLinux::isFileOpen(FileHandle fileHandle)
{
    auto* file = static_cast<FsFile*>(fileHandle);
    return file != nullptr && file->isOpen();
}

bool FileSystemLinux::pollAsyncRead(bool* outSuccess)
{
    if (outSuccess != nullptr)
        *outSuccess = true;
    return false; // never busy
}

int FileSystemLinux::createInstrumentsList(const char* path, char** list, uint8_t list_length,
                                           uint32_t* sizeOut)
{
    const std::string abs = resolve(path, false);
    if (abs.empty())
        return kListError;

    int found = 0;
    for (const auto& entry : readDir(abs))
    {
        if (found >= list_length)
            break;
        if (nameStartsWithHidden(entry.name) || entry.isDir)
            continue;
        const std::string& name = entry.name;
        if (name.size() < 5 || !hasExtCI(name, ".pti"))
            continue;
        if (!isdigit(static_cast<unsigned char>(name[0])))
            continue;
        int idx1 = name[0] - '0';
        int idx2 = -1;
        size_t p = 1;
        if (p < name.size() && isdigit(static_cast<unsigned char>(name[p])))
        {
            idx2 = name[p] - '0';
            ++p;
        }
        if (p >= name.size() || name[p] != ' ')
            continue;
        ++p;
        if (idx2 >= 0)
            idx1 = idx1 * 10 + idx2;
        if (idx1 < 1 || idx1 > 48)
            continue;
        --idx1;
        if (list[idx1] != nullptr)
            continue;
        const int len = static_cast<int>(name.size() - 4 /*.pti*/ - p);
        list[idx1] = new char[len + 1];
        strncpy(list[idx1], name.c_str() + p, len);
        list[idx1][len] = 0;
        *sizeOut += getFileSize((abs + "/" + name).c_str());
        ++found;
    }
    return found;
}

int FileSystemLinux::countContainedFiles(const char* path)
{
    const std::string abs = resolve(path, false);
    int count = 0;
    if (abs.empty())
        return 0;
    for (const auto& entry : readDir(abs))
    {
        if (nameStartsWithHidden(entry.name))
            continue;
        if (!entry.isDir)
        {
            if (!hasExtCI(entry.name, ".wav"))
                continue;
            if (abs.size() + entry.name.size() > kMaxFatPath)
                continue;
        }
        ++count;
    }
    return count;
}

int FileSystemLinux::createFilesList(const char* path, uint8_t start_line, char** list,
                                     uint8_t list_length, uint16_t max_used_memory,
                                     enListFileFilter filter)
{
    for (uint8_t i = 0; i < list_length; ++i)
    {
        if (list[i] != nullptr)
        {
            delete[] list[i];
            list[i] = nullptr;
        }
    }

    uint8_t n = start_line;
    if (max_used_memory < 255)
        return n;

    const std::string abs = resolve(path, false);
    if (abs.empty())
        return kListError;

    uint16_t memoryUsed = 0;
    for (const auto& entry : readDir(abs))
    {
        if (n >= list_length)
            break;
        if (memoryUsed > max_used_memory - 255)
            break;
        if (!filterFileEntry(entry, filter))
            continue;
        uint16_t len = static_cast<uint16_t>(entry.name.size() + 1);
        if (entry.isDir)
            len += 1;
        list[n] = new char[len];
        memoryUsed += len;
        if (entry.isDir)
        {
            strcpy(list[n], "/");
            strcat(list[n], entry.name.c_str());
        }
        else
        {
            strcpy(list[n], entry.name.c_str());
        }
        ++n;
    }
    return n;
}

void FileSystemLinux::listDirContents(const char* dirPath, DirContentType contentType,
                                      std::function<bool(const char* name)> nameFilter,
                                      char* namesBuffer, int namesBufferSize, int maxNameLen,
                                      int& outNamesCount, char** fileList)
{
    const int capacity = outNamesCount;
    outNamesCount = 0;
    const std::string abs = resolve(dirPath, false);
    if (abs.empty() || fileList == nullptr)
        return;

    int listPos = 0;
    for (const auto& entry : readDir(abs))
    {
        if (listPos >= capacity)
            break;
        if (nameStartsWithHidden(entry.name))
            continue;

        int nameLen;
        if (contentType == kFolders)
        {
            if (!entry.isDir || isMacMetaFolder(entry.name))
                continue;
            if (nameFilter && !nameFilter(entry.name.c_str()))
                continue;
            nameLen = static_cast<int>(entry.name.size()) + 2;
        }
        else
        {
            if (entry.isDir || isMacMetaFile(entry.name))
                continue;
            if (nameFilter && !nameFilter(entry.name.c_str()))
                continue;
            nameLen = static_cast<int>(entry.name.size()) + 1;
        }

        if (nameLen > namesBufferSize)
            break;
        if (nameLen > maxNameLen)
            continue;

        fileList[listPos] = namesBuffer;
        if (entry.isDir)
        {
            *namesBuffer = '/';
            namesBuffer++;
        }
        polystrncpy(namesBuffer, entry.name.c_str(), maxNameLen + 1);
        namesBuffer += nameLen;
        namesBufferSize -= nameLen;
        ++listPos;
    }
    outNamesCount = listPos;
    std::sort(fileList, fileList + outNamesCount,
              [](const char* a, const char* b) { return compareStrings(a, b); });
}

int FileSystemLinux::readNbFiles(const char* romPath)
{
    const std::string abs = resolve(romPath, false);
    return static_cast<int>(readDir(abs).size());
}

bool FileSystemLinux::nesDir_open(const char* path)
{
    nesDir_close();
    const std::string abs = resolve(path, false);
    if (abs.empty())
        return false;
    nes.entries = readDir(abs);
    nes.pos = 0;
    nes.sizes.clear();
    for (const auto& entry : nes.entries)
    {
        struct stat st {};
        std::string full = abs + "/" + entry.name;
        nes.sizes.push_back(stat(full.c_str(), &st) == 0 && !S_ISDIR(st.st_mode) ? st.st_size : 0);
    }
    return true;
}

bool FileSystemLinux::nesDir_readItem(char* path, uint8_t* isDir, uint8_t* isHid, uint32_t* size)
{
    if (nes.pos >= nes.entries.size())
        return false;
    const auto& entry = nes.entries[nes.pos];
    *isDir = entry.isDir ? 1 : 0;
    *isHid = nameStartsWithHidden(entry.name) ? 1 : 0;
    if (size != nullptr)
        *size = static_cast<uint32_t>(nes.sizes[nes.pos]);
    strcpy(path, entry.name.c_str());
    ++nes.pos;
    return true;
}

void FileSystemLinux::nesDir_close()
{
    nes.entries.clear();
    nes.sizes.clear();
    nes.pos = 0;
}
