#pragma once

#include <cstdint>
#include <fstream>
#include <filesystem>
#include <string>
#include <vector>

namespace Utils
{
    namespace Detail
    {
        // 大端序写入 32 位无符号整数
        inline void AppendBigEndianU32(std::vector<uint8_t>& OutBytes, uint32_t InValue)
        {
            OutBytes.push_back(static_cast<uint8_t>((InValue >> 24) & 0xFF));
            OutBytes.push_back(static_cast<uint8_t>((InValue >> 16) & 0xFF));
            OutBytes.push_back(static_cast<uint8_t>((InValue >> 8) & 0xFF));
            OutBytes.push_back(static_cast<uint8_t>(InValue & 0xFF));
        }

        // 计算标准 IEEE 802.3 CRC-32 (PNG Chunk 校验)
        inline uint32_t ComputeCRC32(const uint8_t* InData, size_t InLength)
        {
            static const auto Table = []()
            {
                std::vector<uint32_t> CrcTable(256);
                for (uint32_t i = 0; i < 256; ++i)
                {
                    uint32_t C = i;
                    for (uint32_t k = 0; k < 8; ++k)
                    {
                        if (C & 1U)
                        {
                            C = 0xEDB88320U ^ (C >> 1);
                        }
                        else
                        {
                            C >>= 1;
                        }
                    }
                    CrcTable[i] = C;
                }
                return CrcTable;
            }();

            uint32_t Crc = 0xFFFFFFFFU;
            for (size_t i = 0; i < InLength; ++i)
            {
                Crc = Table[(Crc ^ InData[i]) & 0xFFU] ^ (Crc >> 8);
            }
            return Crc ^ 0xFFFFFFFFU;
        }

        // 计算 Adler-32 校验和 (Zlib 尾部校验)
        inline uint32_t ComputeAdler32(const uint8_t* InData, size_t InLength)
        {
            constexpr uint32_t ModAdler = 65521U;
            uint32_t S1 = 1U;
            uint32_t S2 = 0U;

            for (size_t i = 0; i < InLength; ++i)
            {
                S1 = (S1 + InData[i]) % ModAdler;
                S2 = (S2 + S1) % ModAdler;
            }

            return (S2 << 16) | S1;
        }

        // 追加标准 PNG Chunk: [Length(4 BE)][Type(4)][Data(Length)][CRC32(4 BE)]
        inline void AppendPNGChunk(
            std::vector<uint8_t>& OutBuffer,
            const char InType[4],
            const uint8_t* InData,
            uint32_t InLength)
        {
            AppendBigEndianU32(OutBuffer, InLength);

            const size_t TypeOffset = OutBuffer.size();
            OutBuffer.push_back(static_cast<uint8_t>(InType[0]));
            OutBuffer.push_back(static_cast<uint8_t>(InType[1]));
            OutBuffer.push_back(static_cast<uint8_t>(InType[2]));
            OutBuffer.push_back(static_cast<uint8_t>(InType[3]));

            if (InData != nullptr && InLength > 0)
            {
                OutBuffer.insert(OutBuffer.end(), InData, InData + InLength);
            }

            const uint32_t Crc = ComputeCRC32(OutBuffer.data() + TypeOffset, 4 + InLength);
            AppendBigEndianU32(OutBuffer, Crc);
        }
    }

    // 零依赖标准 PNG 写入器 (8-bit RGBA, 无压缩 DEFLATE Stored Blocks)
    inline bool SavePNG(const std::string& InFilePath, uint32_t InWidth, uint32_t InHeight, const uint8_t* InRgbaData)
    {
        if (InFilePath.empty() || InWidth == 0 || InHeight == 0 || InRgbaData == nullptr)
        {
            return false;
        }

        // 自动创建父目录
        std::filesystem::path OutputPath(InFilePath);
        if (OutputPath.has_parent_path())
        {
            std::error_code ErrorCode;
            std::filesystem::create_directories(OutputPath.parent_path(), ErrorCode);
        }

        // 1. 构建未过滤的原始扫描行数据 (每行前缀 0x00 表示 Filter Type = None)
        const size_t RowBytes = static_cast<size_t>(InWidth) * 4;
        const size_t RawSize = static_cast<size_t>(InHeight) * (1 + RowBytes);
        std::vector<uint8_t> RawScanlines;
        RawScanlines.reserve(RawSize);

        for (uint32_t Y = 0; Y < InHeight; ++Y)
        {
            RawScanlines.push_back(0x00); // Filter: None
            const uint8_t* RowPtr = InRgbaData + static_cast<size_t>(Y) * RowBytes;
            RawScanlines.insert(RawScanlines.end(), RowPtr, RowPtr + RowBytes);
        }

        // 2. 构建 Zlib 流 (RFC 1950 + RFC 1951 Stored Blocks)
        const size_t MaxBlockSize = 65535;
        const size_t BlockCount = (RawScanlines.size() + MaxBlockSize - 1) / MaxBlockSize;
        std::vector<uint8_t> ZlibStream;
        ZlibStream.reserve(2 + RawScanlines.size() + BlockCount * 5 + 4);

        // Zlib Header: CMF=0x78 (DEFLATE, 32K window), FLG=0x01 ((0x78*256 + 0x01) % 31 == 0)
        ZlibStream.push_back(0x78);
        ZlibStream.push_back(0x01);

        size_t Offset = 0;
        while (Offset < RawScanlines.size())
        {
            const size_t Remaining = RawScanlines.size() - Offset;
            const uint16_t BlockLen = static_cast<uint16_t>(Remaining > MaxBlockSize ? MaxBlockSize : Remaining);
            const bool bIsFinal = (Offset + BlockLen >= RawScanlines.size());

            // BFINAL (bit 0), BTYPE=00 (uncompressed stored block)
            ZlibStream.push_back(bIsFinal ? 0x01 : 0x00);

            // LEN (2 bytes little-endian)
            ZlibStream.push_back(static_cast<uint8_t>(BlockLen & 0xFF));
            ZlibStream.push_back(static_cast<uint8_t>((BlockLen >> 8) & 0xFF));

            // NLEN (2 bytes little-endian, bitwise NOT of LEN)
            const uint16_t NLen = static_cast<uint16_t>(~BlockLen);
            ZlibStream.push_back(static_cast<uint8_t>(NLen & 0xFF));
            ZlibStream.push_back(static_cast<uint8_t>((NLen >> 8) & 0xFF));

            ZlibStream.insert(
                ZlibStream.end(),
                RawScanlines.begin() + static_cast<std::ptrdiff_t>(Offset),
                RawScanlines.begin() + static_cast<std::ptrdiff_t>(Offset + BlockLen)
            );
            Offset += BlockLen;
        }

        // Zlib Trailer: Adler-32 (4 bytes big-endian)
        const uint32_t Adler = Detail::ComputeAdler32(RawScanlines.data(), RawScanlines.size());
        Detail::AppendBigEndianU32(ZlibStream, Adler);

        // 3. 组装完整 PNG 文件
        std::vector<uint8_t> PngBytes;
        PngBytes.reserve(8 + 25 + 12 + ZlibStream.size() + 12);

        // PNG 文件签名 (8 字节)
        static constexpr uint8_t PngSignature[8] = { 0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A };
        PngBytes.insert(PngBytes.end(), PngSignature, PngSignature + 8);

        // IHDR Chunk (13 字节)
        std::vector<uint8_t> Ihdr;
        Ihdr.reserve(13);
        Detail::AppendBigEndianU32(Ihdr, InWidth);
        Detail::AppendBigEndianU32(Ihdr, InHeight);
        Ihdr.push_back(8); // Bit depth: 8
        Ihdr.push_back(6); // Color type: 6 (Truecolor + Alpha / RGBA)
        Ihdr.push_back(0); // Compression method: 0 (DEFLATE)
        Ihdr.push_back(0); // Filter method: 0
        Ihdr.push_back(0); // Interlace method: 0 (None)
        Detail::AppendPNGChunk(PngBytes, "IHDR", Ihdr.data(), static_cast<uint32_t>(Ihdr.size()));

        // IDAT Chunk
        Detail::AppendPNGChunk(PngBytes, "IDAT", ZlibStream.data(), static_cast<uint32_t>(ZlibStream.size()));

        // IEND Chunk
        Detail::AppendPNGChunk(PngBytes, "IEND", nullptr, 0);

        // 4. 写入磁盘
        std::ofstream OutFile(OutputPath, std::ios::binary | std::ios::trunc);
        if (!OutFile.is_open())
        {
            return false;
        }

        OutFile.write(reinterpret_cast<const char*>(PngBytes.data()), static_cast<std::streamsize>(PngBytes.size()));
        OutFile.flush();
        return OutFile.good();
    }
}
