#pragma once

#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <stop_token>
#include <string>
#include <thread>
#include <vector>

// ステージは、横に並んだ区画に分かれている。1区画が、1つのファイルになっている。
constexpr int kSectionCount = 6;
constexpr int kSectionColumns = 20;
constexpr int kStageRows = 12;
constexpr int kStageColumns = kSectionCount * kSectionColumns;
constexpr float kTileSize = 32.0f;
constexpr float kSectionWidth = kSectionColumns * kTileSize;
constexpr float kStageWidth = kSectionCount * kSectionWidth;
constexpr float kStageHeight = kStageRows * kTileSize;

// 1区画分の配置
//   . 空   # 地面   B ブロック   o コイン   P 開始地点   G ゴール
struct SectionData
{
    std::array<std::string, kStageRows> rows;

    char Get(int column, int row) const
    {
        return rows[static_cast<std::size_t>(row)][static_cast<std::size_t>(column)];
    }
};

constexpr bool IsSolidTile(char tile)
{
    return tile == '#' || tile == 'B';
}

struct ReadRequest
{
    std::filesystem::path folder;
    int firstSection = 0;
    int sectionCount = 0;
    std::chrono::milliseconds delay{}; // 1区画の読み込みに加える待機
    bool simulateFailure = false;
};

// ワーカースレッドで実行する。失敗したら例外を投げ、受け取る側のfuture::get()に伝わる。
inline std::vector<SectionData> ReadSections(ReadRequest request, std::atomic<int>& readCount, std::stop_token stop)
{
    std::vector<SectionData> sections;
    for (int i = 0; i < request.sectionCount; ++i)
    {
        // ファイルは小さくすぐに読み終わるので、大きなデータを読む時間を待機で再現する
        const auto end = std::chrono::steady_clock::now() + request.delay;
        while (std::chrono::steady_clock::now() < end)
        {
            if (stop.stop_requested())
            {
                return {};
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }

        const std::string name = request.simulateFailure
            ? "missing.txt" : "section" + std::to_string(request.firstSection + i + 1) + ".txt";
        std::ifstream file(request.folder / name);
        if (!file)
        {
            throw std::runtime_error("Cannot open: " + name);
        }

        SectionData section;
        for (std::string& row : section.rows)
        {
            if (!std::getline(file, row) || row.size() != static_cast<std::size_t>(kSectionColumns))
            {
                throw std::runtime_error("Invalid stage data: " + name);
            }
        }
        sections.push_back(std::move(section));
        ++readCount;
    }
    return sections;
}
