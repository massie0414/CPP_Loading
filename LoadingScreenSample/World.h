#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <utility>
#include <vector>

#include "Stage.h"

struct Player
{
    static constexpr float kWidth = 22.0f;
    static constexpr float kHeight = 28.0f;

    float x = 0.0f; // 左端
    float y = 0.0f; // 上端
    float velocityY = 0.0f;
    bool isOnGround = false;
    bool isFacingRight = true;
};

struct Input
{
    bool left = false;
    bool right = false;
    bool jump = false;
};

// ゲームの世界。読み込んだデータから、描画用の画像と当たり判定を作る。
class World
{
public:
    // 画像は1列ごとに作る。拡大しても粗くならないように、タイルを64x64画素で描く。
    static constexpr int kTilePixels = 64;
    static constexpr int kColumnImageHeight = kStageRows * kTilePixels;

    void SetSection(int section, SectionData data)
    {
        sections_[static_cast<std::size_t>(section)] = std::move(data);
    }

    // 1列分の描画用の画像を作る
    void CreateVisualColumn(int column)
    {
        columnImages_[static_cast<std::size_t>(column)] = RenderColumn(column);
    }

    // 1列分の当たり判定を登録する。登録するまで、床も壁もすり抜ける。
    void RegisterCollisionColumn(int column)
    {
        Collider& collider = colliders_[static_cast<std::size_t>(column)];
        for (int row = 0; row < kStageRows; ++row)
        {
            collider.solid[static_cast<std::size_t>(row)] = IsSolidTile(GetTile(column, row));
        }
        collider.isRegistered = true;
    }

    // 足元に当たり判定があることを確かめてから、プレイヤーを置く
    void SpawnPlayer()
    {
        const auto [column, row] = FindSpawnPoint();
        if (!IsSolid(column, row + 1))
        {
            throw std::runtime_error("Spawn point has no floor");
        }
        PlacePlayer(column, row);
    }

    // 悪い例: 足元を確かめずに、プレイヤーを置く
    void SpawnPlayerWithoutCheck()
    {
        const auto [column, row] = FindSpawnPoint();
        PlacePlayer(column, row);
    }

    // walkableRightより右には進めない
    void UpdatePlayer(const Input& input, float walkableRight, float deltaTime)
    {
        constexpr float kSpeed = 300.0f;
        constexpr float kGravity = 1800.0f;
        constexpr float kJumpSpeed = 620.0f;

        // 横の移動。壁に当たったら、移動をやめる。
        const float direction = (input.right ? 1.0f : 0.0f) - (input.left ? 1.0f : 0.0f);
        if (direction != 0.0f)
        {
            player_.isFacingRight = direction > 0.0f;
            const float x = std::clamp(player_.x + direction * kSpeed * deltaTime, 0.0f, walkableRight - Player::kWidth);
            if (!Overlaps(x, player_.y))
            {
                player_.x = x;
            }
        }

        // 縦の移動
        if (input.jump && player_.isOnGround)
        {
            player_.velocityY = -kJumpSpeed;
        }
        player_.velocityY = std::min(player_.velocityY + kGravity * deltaTime, 900.0f);
        player_.isOnGround = false;

        const float y = player_.y + player_.velocityY * deltaTime;
        if (Overlaps(player_.x, player_.y) || !Overlaps(player_.x, y))
        {
            player_.y = y; // すでに床に埋まっているときは、床が後から登録されても止まれない
        }
        else if (player_.velocityY > 0.0f)
        {
            player_.y = std::floor((y + Player::kHeight) / kTileSize) * kTileSize - Player::kHeight;
            player_.velocityY = 0.0f;
            player_.isOnGround = true;
        }
        else
        {
            player_.velocityY = 0.0f; // 天井に頭が当たった
        }
    }

    // プレイヤーが触れているコインを取り、ゴールに着いたかを調べる
    void UpdateItems()
    {
        ForEachTouchedTile(player_.x, player_.y, [this](int column, int row)
        {
            SectionData& section = sections_[static_cast<std::size_t>(column / kSectionColumns)];
            char& tile = section.rows[static_cast<std::size_t>(row)][static_cast<std::size_t>(column % kSectionColumns)];
            if (tile == 'o')
            {
                tile = '.';
                ++coinCount_;
            }
        });

        // ゴールは、飛び越えても着いたことにする
        const int column = static_cast<int>((player_.x + Player::kWidth * 0.5f) / kTileSize);
        for (int row = 0; row < kStageRows; ++row)
        {
            hasReachedGoal_ = hasReachedGoal_ || GetTile(column, row) == 'G';
        }
    }

    char GetTile(int column, int row) const
    {
        const SectionData& section = sections_[static_cast<std::size_t>(column / kSectionColumns)];
        return section.rows.front().empty() ? '.' : section.Get(column % kSectionColumns, row);
    }

    bool IsSolid(int column, int row) const
    {
        return column >= 0 && column < kStageColumns && row >= 0 && row < kStageRows
            && colliders_[static_cast<std::size_t>(column)].solid[static_cast<std::size_t>(row)];
    }

    bool IsCollisionRegistered(int column) const { return colliders_[static_cast<std::size_t>(column)].isRegistered; }

    // 1画素は0xAARRGGBB。まだ作っていない列は空。
    const std::vector<std::uint32_t>& GetColumnImage(int column) const { return columnImages_[static_cast<std::size_t>(column)]; }

    const Player& GetPlayer() const { return player_; }
    int GetCoinCount() const { return coinCount_; }
    bool HasReachedGoal() const { return hasReachedGoal_; }

private:
    struct Collider
    {
        std::array<bool, kStageRows> solid = {};
        bool isRegistered = false;
    };

    std::pair<int, int> FindSpawnPoint() const
    {
        for (int column = 0; column < kStageColumns; ++column)
        {
            for (int row = 0; row < kStageRows - 1; ++row)
            {
                if (GetTile(column, row) == 'P')
                {
                    return { column, row };
                }
            }
        }
        throw std::runtime_error("Spawn point is missing");
    }

    void PlacePlayer(int column, int row)
    {
        player_ = {};
        player_.x = static_cast<float>(column) * kTileSize + (kTileSize - Player::kWidth) * 0.5f;
        player_.y = static_cast<float>(row + 1) * kTileSize - Player::kHeight;
    }

    template <class Function>
    static void ForEachTouchedTile(float x, float y, Function function)
    {
        constexpr float kEpsilon = 0.01f; // 隣のタイルに接しているだけなら、含めない
        const int left = std::max(static_cast<int>(std::floor(x / kTileSize)), 0);
        const int right = std::min(static_cast<int>(std::floor((x + Player::kWidth - kEpsilon) / kTileSize)), kStageColumns - 1);
        const int top = std::max(static_cast<int>(std::floor(y / kTileSize)), 0);
        const int bottom = std::min(static_cast<int>(std::floor((y + Player::kHeight - kEpsilon) / kTileSize)), kStageRows - 1);
        for (int column = left; column <= right; ++column)
        {
            for (int row = top; row <= bottom; ++row)
            {
                function(column, row);
            }
        }
    }

    bool Overlaps(float x, float y) const
    {
        bool overlaps = false;
        ForEachTouchedTile(x, y, [&](int column, int row) { overlaps = overlaps || IsSolid(column, row); });
        return overlaps;
    }

    static std::uint32_t Mix(std::array<int, 3> a, std::array<int, 3> b, float rate)
    {
        std::uint32_t color = 0xFF;
        for (std::size_t i = 0; i < 3; ++i)
        {
            const float value = static_cast<float>(a[i]) + static_cast<float>(b[i] - a[i]) * std::clamp(rate, 0.0f, 1.0f);
            color = (color << 8) | static_cast<std::uint32_t>(value);
        }
        return color;
    }

    std::vector<std::uint32_t> RenderColumn(int column) const
    {
        std::vector<std::uint32_t> pixels(static_cast<std::size_t>(kTilePixels) * kColumnImageHeight);
        const float evening = static_cast<float>(column) / static_cast<float>(kStageColumns - 1); // 右へ進むほど夕方になる
        for (int y = 0; y < kColumnImageHeight; ++y)
        {
            const int row = y / kTilePixels;
            const int v = y % kTilePixels;
            const char tile = GetTile(column, row);
            const bool isTop = row == 0 || !IsSolidTile(GetTile(column, row - 1));
            for (int u = 0; u < kTilePixels; ++u)
            {
                std::uint32_t color = 0;
                if (tile == '#')
                {
                    const bool isGrass = isTop && v < 14 + ((u / 8) % 2) * 5;
                    const bool isStone = (u / 8 * 7 + v / 8 * 13 + column * 5 + row * 3) % 17 == 0;
                    color = isGrass ? 0xFF63B95D : isStone ? 0xFF7A5740 : 0xFF936A4B;
                }
                else if (tile == 'B')
                {
                    const int shifted = (u + (v / 32) * 32) % kTilePixels;
                    color = v % 32 < 3 || shifted < 3 ? 0xFF9C5A33 : 0xFFD98A4E;
                }
                else
                {
                    const float x = static_cast<float>(column * kTilePixels + u);
                    const float h = static_cast<float>(y) / static_cast<float>(kColumnImageHeight);
                    const float farHill = 0.60f + 0.07f * std::sin(x * 0.0043f) + 0.03f * std::sin(x * 0.011f);
                    const float nearHill = 0.73f + 0.05f * std::sin(x * 0.0071f + 2.0f);
                    color = h > nearHill ? Mix({ 126, 190, 140 }, { 150, 120, 120 }, evening)
                        : h > farHill ? Mix({ 150, 205, 190 }, { 190, 140, 140 }, evening)
                        : Mix({ 120 + static_cast<int>(90 * h), 190 + static_cast<int>(50 * h), 250 },
                            { 235, 150 + static_cast<int>(90 * h), 130 + static_cast<int>(40 * h) }, evening);
                }
                pixels[static_cast<std::size_t>(y) * kTilePixels + static_cast<std::size_t>(u)] = color;
            }
        }
        return pixels;
    }

    std::array<SectionData, kSectionCount> sections_;
    std::array<std::vector<std::uint32_t>, kStageColumns> columnImages_;
    std::array<Collider, kStageColumns> colliders_ = {};
    Player player_;
    int coinCount_ = 0;
    bool hasReachedGoal_ = false;
};
