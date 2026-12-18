#include "sfen_stream.h"

#include "misc.h"

#define ZSTD_STATIC_LINKING_ONLY
#include <zstd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdio>
#include <filesystem>

#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace Stockfish::Tools {

namespace {

namespace fs = std::filesystem;
constexpr size_t RecordBytes = sizeof(PackedSfenValue);
static_assert(RecordBytes <= 255);

void put_le(std::uint8_t* output, std::uint64_t value, size_t bytes)
{
    for (size_t i = 0; i < bytes; ++i)
        output[i] = std::uint8_t(value >> (8 * i));
}

class BinzSfenOutputStream : public BasicSfenOutputStream
{
public:
    BinzSfenOutputStream(const std::string& filename, BinzOptions options)
        : destination(has_extension(filename, "binz") ? filename : filename + ".binz"),
          block_size(options.block_size), level(options.zstd_level ? options.zstd_level : ZSTD_CLEVEL_DEFAULT),
          codec(ZSTD_createCCtx(), ZSTD_freeCCtx)
    {
        if (!codec)
        {
            fail("Unable to create Zstd compression context");
            return;
        }
        if (!check_zstd(ZSTD_CCtx_setParameter(codec.get(), ZSTD_c_compressionLevel, level))
            || !check_zstd(ZSTD_CCtx_setParameter(codec.get(), ZSTD_c_checksumFlag, 0)))
            return;

        std::error_code error;
        if (fs::exists(destination, error) || error)
        {
            fail(error ? error.message() : "Output file already exists");
            return;
        }

        open_temporary();
    }

    ~BinzSfenOutputStream() override
    {
        if (file)
            std::fclose(file);
        if (owns_temporary)
        {
            std::error_code ignored;
            fs::remove(temporary, ignored);
        }
    }

    bool good() const override { return !failed; }

    void write(const PSVector& sfens) override
    {
        auto first = sfens.begin();
        while (first != sfens.end() && good())
        {
            auto count = std::min(size_t(sfens.end() - first), block_size - block.size());
            block.insert(block.end(), first, first + count);
            first += count;
            if (block.size() == block_size)
                write_block();
        }
    }

    bool finish() override
    {
        if (!good())
            return false;
        if (!block.empty() && !write_block())
            return false;

        for (const auto offset : offsets)
        {
            std::array<std::uint8_t, 8> entry;
            put_le(entry.data(), offset, entry.size());
            if (!write_bytes(entry.data(), entry.size()))
                return false;
        }
        std::array<std::uint8_t, 19> footer{'B', 'I', 'N', 'Z', 1};
        put_le(footer.data() + 5, records, 8);
        put_le(footer.data() + 13, block_size, 4);
        footer[17] = RecordBytes;
        footer[18] = std::uint8_t(level);
        if (!write_bytes(footer.data(), footer.size()))
            return false;

        const int close_status = std::fclose(file);
        file = nullptr;
        if (close_status)
            return fail("Cannot close output file");

#ifdef _WIN32
        if (!MoveFileW(temporary.c_str(), destination.c_str()))
            return fail(std::error_code(int(GetLastError()), std::system_category()).message());
        owns_temporary = false;
#else
        // Publish without replacing a destination created while datagen was running.
        std::error_code error;
        fs::create_hard_link(temporary, destination, error);
        if (error)
            return fail(error.message());
        fs::remove(temporary, error);
        owns_temporary = bool(error);
#endif
        return true;
    }

private:
    void open_temporary()
    {
        // Leave collision files alone. They can belong to another run or to an interrupted one.
        for (unsigned suffix = 0; ; ++suffix)
        {
            temporary = destination;
            temporary += ".tmp";
            if (suffix)
                temporary += "." + std::to_string(suffix);

#ifdef _WIN32
            const HANDLE handle = CreateFileW(temporary.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                                              FILE_ATTRIBUTE_NORMAL, nullptr);
            if (handle == INVALID_HANDLE_VALUE)
            {
                const auto code = GetLastError();
                if (code == ERROR_FILE_EXISTS || code == ERROR_ALREADY_EXISTS)
                    continue;
                temporary_error(std::error_code(int(code), std::system_category()));
                return;
            }

            owns_temporary = true;
            const int descriptor = _open_osfhandle(reinterpret_cast<std::intptr_t>(handle), _O_WRONLY | _O_BINARY);
            if (descriptor < 0)
            {
                const std::error_code error(errno, std::generic_category());
                CloseHandle(handle);
                temporary_error(error);
                return;
            }
            file = _fdopen(descriptor, "wb");
            if (!file)
            {
                const std::error_code error(errno, std::generic_category());
                _close(descriptor);
                temporary_error(error);
            }
#else
            file = std::fopen(temporary.c_str(), "wbx");
            if (!file)
            {
                const int code = errno;
                if (code == EEXIST)
                    continue;
                temporary_error(std::error_code(code, std::generic_category()));
                return;
            }
            owns_temporary = true;
#endif
            return;
        }
    }

    void temporary_error(const std::error_code& error)
    {
        fail("Cannot create temporary output file " + temporary.string() + ": " + error.message());
    }

    bool write_block()
    {
        const auto decoded = block.size() * RecordBytes;
        const auto bound = ZSTD_compressBound(decoded);
        if (!check_zstd(bound))
            return false;
        frame.resize(bound);
        const auto size = ZSTD_compress2(codec.get(), frame.data(), frame.size(), block.data(), decoded);
        if (!check_zstd(size))
            return false;
        const auto prefix = ZSTD_frameHeaderSize(frame.data(), size);
        if (!check_zstd(prefix))
            return false;

        // BINZ stores standard Zstd blocks without the frame prefix. Equal stored and
        // decoded sizes mean the reader must use the bytes as raw PackedSfen records.
        const auto compressed = size - prefix;
        const bool use_compressed = compressed < decoded;
        const auto stored = use_compressed ? compressed : decoded;
        const void* payload = use_compressed ? static_cast<const void*>(frame.data() + prefix) : block.data();
        if (!write_bytes(payload, stored))
            return false;

        offsets.push_back(offsets.back() + stored);
        records += block.size();
        block.clear();
        return true;
    }

    bool write_bytes(const void* data, size_t size)
    {
        return std::fwrite(data, 1, size, file) == size || fail("Cannot write output file");
    }

    bool check_zstd(size_t result)
    {
        return !ZSTD_isError(result) || fail(ZSTD_getErrorName(result));
    }

    bool fail(const std::string& message)
    {
        sync_cout << "ERROR (binz): " << destination.string() << ": " << message << sync_endl;
        failed = true;
        return false;
    }

    fs::path destination, temporary;
    const size_t block_size;
    const int level;
    std::unique_ptr<ZSTD_CCtx, decltype(&ZSTD_freeCCtx)> codec;
    std::FILE* file = nullptr;
    bool failed = false, owns_temporary = false;
    PSVector block;
    std::vector<std::uint8_t> frame;
    std::vector<std::uint64_t> offsets{0};
    std::uint64_t records = 0;
};

} // namespace

bool valid_binz_level(int level)
{
    return level >= std::max(-128, ZSTD_minCLevel()) && level <= std::min(127, ZSTD_maxCLevel());
}

std::unique_ptr<BasicSfenOutputStream> create_binz_sfen_output(const std::string& filename, BinzOptions options)
{
    return std::make_unique<BinzSfenOutputStream>(filename, options);
}

} // namespace Stockfish::Tools
