#ifndef _SFEN_STREAM_H_
#define _SFEN_STREAM_H_

#include "packed_sfen.h"
#include "sfen_packer.h"

#include <cassert>
#include <optional>
#include <fstream>
#include <string>
#include <memory>

namespace Stockfish {
    struct Variant;
    class Thread;
}

namespace Stockfish::Tools {

    enum struct SfenOutputType
    {
        Bin,
        Binz,
        Epd
    };

    struct BinzOptions
    {
        std::uint32_t block_size = 16384;
        int zstd_level = 3;
        std::uint64_t records = 0;
    };

    static bool ends_with(const std::string& lhs, const std::string& end)
    {
        if (end.size() > lhs.size()) return false;

        return std::equal(end.rbegin(), end.rend(), lhs.rbegin());
    }

    static bool has_extension(const std::string& filename, const std::string& extension)
    {
        return ends_with(filename, "." + extension);
    }

    static std::string filename_with_extension(const std::string& filename, const std::string& ext)
    {
        if (ends_with(filename, ext))
        {
            return filename;
        }
        else
        {
            return filename + "." + ext;
        }
    }

    struct BasicSfenInputStream
    {
        virtual std::optional<PackedSfenValue> next() = 0;
        virtual bool eof() const = 0;
        virtual ~BasicSfenInputStream() {}
    };

    struct BinSfenInputStream : BasicSfenInputStream
    {
        static constexpr auto openmode = std::ios::in | std::ios::binary;
        static inline const std::string extension = "bin";

        BinSfenInputStream(std::string filename) :
            m_stream(filename, openmode),
            m_eof(!m_stream)
        {
        }

        std::optional<PackedSfenValue> next() override
        {
            PackedSfenValue e;
            if(m_stream.read(reinterpret_cast<char*>(&e), sizeof(PackedSfenValue)))
            {
                return e;
            }
            else
            {
                m_eof = true;
                return std::nullopt;
            }
        }

        bool eof() const override
        {
            return m_eof;
        }

        ~BinSfenInputStream() override {}

    private:
        std::fstream m_stream;
        bool m_eof;
    };

    struct BasicSfenOutputStream
    {
        virtual void write(const PSVector& sfens) = 0;
        virtual bool good() const { return true; }
        virtual bool finish() { return true; }
        virtual ~BasicSfenOutputStream() {}
    };

    struct BinSfenOutputStream : BasicSfenOutputStream
    {
        static constexpr auto openmode = std::ios::out | std::ios::binary | std::ios::app;
        static inline const std::string extension = "bin";

        BinSfenOutputStream(std::string filename) :
            m_stream(filename_with_extension(filename, extension), openmode)
        {
        }

        void write(const PSVector& sfens) override
        {
            m_stream.write(reinterpret_cast<const char*>(sfens.data()), sizeof(PackedSfenValue) * sfens.size());
        }

        ~BinSfenOutputStream() override {}

    private:
        std::fstream m_stream;
    };

    struct EpdSfenOutputStream : BasicSfenOutputStream
    {
        static constexpr auto openmode = std::ios::out | std::ios::app;
        static inline const std::string extension = "epd";

        EpdSfenOutputStream(std::string filename);

        void write(const PSVector& sfens) override;

        ~EpdSfenOutputStream() override {}

    private:
        std::fstream m_stream;
    };

    inline std::unique_ptr<BasicSfenInputStream> open_sfen_input_file(const std::string& filename)
    {
        if (has_extension(filename, BinSfenInputStream::extension))
            return std::make_unique<BinSfenInputStream>(filename);

        return nullptr;
    }

    struct ReplayPly
    {
        std::uint32_t move;
        std::int16_t score;
        bool excluded;
        unsigned kind;
        bool wall;
    };

    struct BinzReplayOutput
    {
        virtual bool good() const = 0;
        virtual bool write_game(const std::vector<ReplayPly>& moves, size_t retained,
                                std::int8_t white_result, Thread& thread) = 0;
        virtual bool finish() = 0;
        virtual ~BinzReplayOutput() = default;
    };

#ifdef USE_ZSTD
    std::unique_ptr<BinzReplayOutput> create_binz_replay_output(const std::string& filename,
                                                               BinzOptions options,
                                                               const Variant& variant,
                                                               std::uint64_t save_every);
    bool valid_binz_level(int level);
    std::unique_ptr<BasicSfenOutputStream> create_binz_sfen_output(const std::string& filename,
                                                                 BinzOptions options);
#endif

    inline std::unique_ptr<BasicSfenOutputStream> create_new_sfen_output(const std::string& filename,
                                                                       SfenOutputType sfen_output_type,
                                                                       [[maybe_unused]] BinzOptions binz_options = {})
    {
        switch(sfen_output_type)
        {
            case SfenOutputType::Bin:
                return std::make_unique<BinSfenOutputStream>(filename);
            case SfenOutputType::Binz:
#ifdef USE_ZSTD
                return create_binz_sfen_output(filename, binz_options);
#else
                return nullptr;
#endif
            case SfenOutputType::Epd:
                return std::make_unique<EpdSfenOutputStream>(filename);
        }

        assert(false);
        return nullptr;
    }

    inline std::unique_ptr<BasicSfenOutputStream> create_new_sfen_output(const std::string& filename)
    {
        if (has_extension(filename, BinSfenOutputStream::extension))
            return std::make_unique<BinSfenOutputStream>(filename);

        return nullptr;
    }
}

#endif
