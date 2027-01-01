// ロード画面中に何を済ませるかのサンプル (Win32 + Direct2D)
//
// 横スクロールのゲームで、ロード画面を閉じるタイミングを3通りに変えて比べます。
//   1: 読み込みだけ   ファイルを読み終えたら始める。床の当たり判定がなく、落下する。
//   2: 開始エリア     開始エリアの準備が終わったら始め、残りはプレイ中に準備する
//   3: ステージ全体   ステージ全体の準備が終わったら始める
//
// Stage.h  : ステージのファイルの読み込み (ワーカースレッド)
// World.h  : 描画用の画像、当たり判定、プレイヤー
// Game.h   : ロードの進行と、プレイ開始の判断
// Canvas.h : Direct2Dを使う描画の補助

#define NOMINMAX
#include <windows.h>
#include <dwmapi.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <filesystem>
#include <format>
#include <memory>
#include <string>

#include "Canvas.h"
#include "Game.h"

#pragma comment(lib, "dwmapi.lib")

namespace
{
    // 画面はこの大きさを基準に設計し、ウィンドウサイズに合わせて拡大縮小する
    constexpr float kCanvasWidth = 1280.0f;
    constexpr float kCanvasHeight = 720.0f;
    constexpr float kMargin = 40.0f;

    constexpr Rect kGameView = { kMargin, 92.0f, 800.0f, kStageHeight };
    constexpr Rect kStatusPanel = { 856.0f, 92.0f, 384.0f, kStageHeight };
    constexpr Rect kSectionPanel = { kMargin, 488.0f, 1200.0f, 186.0f };

    constexpr Color kBackgroundColor = Rgb(24, 27, 36);
    constexpr Color kPanelColor = Rgb(36, 41, 54);
    constexpr Color kSlotColor = Rgb(50, 55, 75);
    constexpr Color kTextColor = Rgb(236, 239, 248);
    constexpr Color kSubTextColor = Rgb(160, 166, 184);
    constexpr Color kBlue = Rgb(82, 178, 255);
    constexpr Color kYellow = Rgb(255, 209, 84);
    constexpr Color kGreen = Rgb(112, 224, 128);
    constexpr Color kRed = Rgb(255, 104, 104);
    constexpr Color kOutlineColor = Rgb(50, 44, 60);

    struct ModeInfo
    {
        const wchar_t* name;
        const wchar_t* note;
    };
    constexpr std::array<ModeInfo, 3> kModes = { {
        { L"1: 読み込みだけ", L"悪い例: ファイルを読み終えたら、すぐに始めます。床の当たり判定は、まだありません。" },
        { L"2: 開始エリア", L"開始エリアの準備が終わったら始めます。残りの区画は、プレイ中に準備します。" },
        { L"3: ステージ全体", L"ステージ全体の準備が終わるまで、ロード画面を出し続けます。" },
    } };
    constexpr std::array<int, 3> kDelays = { 400, 3000, 100 };

    Canvas g_canvas(kCanvasWidth, kCanvasHeight);
    std::filesystem::path g_stageFolder;
    std::unique_ptr<Game> g_game;
    Input g_input;
    int g_mode = 1;
    std::size_t g_delayIndex = 0;
    bool g_simulateFailure = false;
    bool g_showCollision = true;
    std::array<double, 3> g_loadingSeconds = {}; // 起動してから最後に測った値。0なら、まだ測っていない。

    // 描画用の画像から作ったビットマップ
    std::array<Microsoft::WRL::ComPtr<ID2D1Bitmap>, kStageColumns> g_bitmaps;
    int g_canvasGeneration = 0;

    void RestartGame()
    {
        g_game.reset(); // 前の読み込みを止めてから、新しく始める
        g_bitmaps = {};
        g_game = std::make_unique<Game>(g_stageFolder, static_cast<StartMode>(g_mode),
            std::chrono::milliseconds(kDelays[g_delayIndex]), g_simulateFailure);
    }

    void UpdateGame()
    {
        const bool wasLoading = g_game->GetScene() == Scene::Loading;
        g_game->Update(g_input);
        if (wasLoading && g_game->GetScene() == Scene::Playing)
        {
            g_loadingSeconds[static_cast<std::size_t>(g_mode)] = g_game->GetLoadingSeconds();
        }
    }

    // ------------------------------------------------------------
    // 操作
    // ------------------------------------------------------------
    void OnKey(HWND hwnd, WPARAM key, bool isDown, bool isRepeat)
    {
        switch (key)
        {
        case VK_LEFT:
            g_input.left = isDown;
            return;
        case VK_RIGHT:
            g_input.right = isDown;
            return;
        case VK_SPACE:
            g_input.jump = isDown;
            return;
        }
        if (!isDown || isRepeat)
        {
            return;
        }

        switch (key)
        {
        case '1':
        case '2':
        case '3':
            g_mode = static_cast<int>(key - '1');
            RestartGame();
            break;
        case 'R':
            RestartGame();
            break;
        case 'D':
            g_delayIndex = (g_delayIndex + 1) % kDelays.size();
            g_loadingSeconds = {};
            RestartGame();
            break;
        case 'F':
            g_simulateFailure = !g_simulateFailure;
            RestartGame();
            break;
        case 'C':
            g_showCollision = !g_showCollision;
            break;
        case VK_ESCAPE:
            DestroyWindow(hwnd);
            break;
        }
    }

    // ------------------------------------------------------------
    // ゲーム画面
    // ------------------------------------------------------------
    void DrawFrame(Canvas& g, const Color& color, const Rect& rect, float thickness)
    {
        const float right = rect.x + rect.width;
        const float bottom = rect.y + rect.height;
        g.DrawLine(color, rect.x, rect.y, right, rect.y, thickness);
        g.DrawLine(color, right, rect.y, right, bottom, thickness);
        g.DrawLine(color, right, bottom, rect.x, bottom, thickness);
        g.DrawLine(color, rect.x, bottom, rect.x, rect.y, thickness);
    }

    void DrawCharacter(Canvas& g, float x, float y, bool isFacingRight, bool isWalking)
    {
        const double seconds = std::chrono::duration<double>(Game::Clock::now().time_since_epoch()).count();
        const float step = isWalking ? static_cast<float>(std::sin(seconds * 18.0)) * 4.0f : 0.0f;
        const float face = isFacingRight ? 3.0f : -3.0f;
        const float center = x + Player::kWidth * 0.5f;
        g.FillCircle(kOutlineColor, center - 5.0f + step, y + 25.0f, 4.0f);
        g.FillCircle(kOutlineColor, center + 5.0f - step, y + 25.0f, 4.0f);
        g.FillCircle(kOutlineColor, center, y + 12.0f, 13.5f);
        g.FillCircle(Rgb(255, 120, 110), center, y + 12.0f, 11.5f);
        g.FillCircle(Rgb(255, 255, 255), center + face - 4.0f, y + 9.0f, 3.5f);
        g.FillCircle(Rgb(255, 255, 255), center + face + 4.0f, y + 9.0f, 3.5f);
        g.FillCircle(kOutlineColor, center + face * 1.3f - 4.0f, y + 9.0f, 1.8f);
        g.FillCircle(kOutlineColor, center + face * 1.3f + 4.0f, y + 9.0f, 1.8f);
    }

    void DrawStageColumn(Canvas& g, int column, float x)
    {
        const World& world = g_game->GetWorld();
        const auto& pixels = world.GetColumnImage(column);
        auto& bitmap = g_bitmaps[static_cast<std::size_t>(column)];
        if (!bitmap && !pixels.empty())
        {
            bitmap = g.CreateImage(pixels.data(), World::kTilePixels, World::kColumnImageHeight);
        }
        if (bitmap)
        {
            g.DrawImage(bitmap.Get(), { x, kGameView.y, kTileSize, kStageHeight });
        }
        else
        {
            // 画像ができていない場所は、方眼にする
            DrawFrame(g, kSlotColor, { x, kGameView.y, kTileSize, kStageHeight }, 1.0f);
            for (int row = 1; row < kStageRows; ++row)
            {
                const float y = kGameView.y + static_cast<float>(row) * kTileSize;
                g.DrawLine(kSlotColor, x, y, x + kTileSize, y, 1.0f);
            }
            return;
        }

        for (int row = 0; row < kStageRows; ++row)
        {
            const float y = kGameView.y + static_cast<float>(row) * kTileSize;
            const char tile = world.GetTile(column, row);
            if (tile == 'o')
            {
                g.FillCircle(Rgb(176, 120, 20), x + 16.0f, y + 16.0f, 10.0f);
                g.FillCircle(kYellow, x + 16.0f, y + 16.0f, 8.0f);
            }
        }
    }

    // 旗は隣の列にもはみ出すので、すべての列を描いた後に描く
    void DrawGoal(Canvas& g, int column, float x)
    {
        for (int row = 0; row < kStageRows; ++row)
        {
            if (g_game->GetWorld().GetTile(column, row) == 'G')
            {
                const float y = kGameView.y + static_cast<float>(row) * kTileSize;
                g.DrawLine(kOutlineColor, x + 8.0f, y - 96.0f, x + 8.0f, y + kTileSize, 5.0f);
                g.FillRect(kRed, { x + 10.0f, y - 94.0f, 52.0f, 32.0f });
                g.DrawText(L"GOAL", x + 36.0f, y - 90.0f, 15.0f, kTextColor, Align::Center, true);
            }
        }
    }

    // 当たり判定が登録されている面を緑の線、登録されていない面を赤い破線で示す
    void DrawCollision(Canvas& g, int column, float x)
    {
        const World& world = g_game->GetWorld();
        const bool isRegistered = world.IsCollisionRegistered(column);
        for (int row = 1; row < kStageRows; ++row)
        {
            if (IsSolidTile(world.GetTile(column, row)) && !IsSolidTile(world.GetTile(column, row - 1)))
            {
                const float y = kGameView.y + static_cast<float>(row) * kTileSize;
                if (isRegistered)
                {
                    g.DrawLine(Rgb(20, 130, 60), x, y, x + kTileSize, y, 4.0f);
                }
                else
                {
                    g.DrawLine(Rgb(220, 30, 40), x + 4.0f, y, x + 14.0f, y, 4.0f);
                    g.DrawLine(Rgb(220, 30, 40), x + 20.0f, y, x + 30.0f, y, 4.0f);
                }
            }
        }
    }

    void DrawLoadingScreen(Canvas& g)
    {
        const float center = kGameView.x + kGameView.width * 0.5f;
        g.FillRect(Rgb(14, 16, 23), kGameView);

        // 準備の進み具合。読み込み、画像、当たり判定を、同じ重みで数える。
        const int required = g_game->GetRequiredSections();
        float done = 0.0f;
        for (int i = 0; i < required; ++i)
        {
            const Game::SectionProgress& section = g_game->GetSection(i);
            done += i < g_game->GetReadCount() ? 1.0f : 0.0f;
            done += static_cast<float>(section.visualColumns + section.collisionColumns) / static_cast<float>(kSectionColumns);
        }
        const float rate = done / static_cast<float>(required * 3);

        constexpr float kBarWidth = 480.0f;
        const float left = center - kBarWidth * 0.5f;
        g.DrawText(L"NOW LOADING", center, 190.0f, 34.0f, kTextColor, Align::Center, true);
        DrawCharacter(g, left + kBarWidth * rate - Player::kWidth * 0.5f, 268.0f, true, true);
        g.FillRect(kSlotColor, { left, 302.0f, kBarWidth, 14.0f });
        g.FillRect(kBlue, { left, 302.0f, kBarWidth * rate, 14.0f });
        g.DrawText(L"ロード中もメインスレッドは止まらず、画面の更新を続けています", center, 336.0f, 16.0f, kSubTextColor, Align::Center);
    }

    void DrawMessage(Canvas& g, const Color& color, const std::wstring& title, const std::wstring& note)
    {
        const float center = kGameView.x + kGameView.width * 0.5f;
        const Rect box = { center - 330.0f, 150.0f, 660.0f, 104.0f };
        g.FillRect(kBackgroundColor, box);
        DrawFrame(g, color, box, 3.0f);
        g.DrawText(title, center, box.y + 14.0f, 26.0f, color, Align::Center, true);
        g.DrawText(note, center, box.y + 60.0f, 17.0f, kTextColor, Align::Center);
    }

    void DrawGameView(Canvas& g)
    {
        g.PushClip(kGameView);
        const World& world = g_game->GetWorld();
        const Player& player = world.GetPlayer();
        const Scene scene = g_game->GetScene();
        if (scene == Scene::Loading)
        {
            DrawLoadingScreen(g);
        }
        else if (scene == Scene::Failed)
        {
            g.FillRect(kPanelColor, kGameView);
        }
        else
        {
            g.FillRect(kPanelColor, kGameView);
            const float cameraX = std::round(std::clamp(player.x - 300.0f, 0.0f, kStageWidth - kGameView.width));
            const int first = static_cast<int>(cameraX / kTileSize);
            const int last = std::min(static_cast<int>((cameraX + kGameView.width) / kTileSize), kStageColumns - 1);
            const auto toX = [&](int column) { return kGameView.x + static_cast<float>(column) * kTileSize - cameraX; };
            for (int column = first; column <= last; ++column)
            {
                DrawStageColumn(g, column, toX(column));
            }
            for (int column = first; column <= last; ++column)
            {
                DrawGoal(g, column, toX(column));
            }
            if (g_showCollision)
            {
                for (int column = first; column <= last; ++column)
                {
                    DrawCollision(g, column, toX(column));
                }
            }

            // 準備が終わっていない区画の入口の扉
            const float walkableRight = g_game->GetWalkableRight();
            if (walkableRight < kStageWidth)
            {
                const float x = kGameView.x + walkableRight - cameraX;
                g.FillRect(kYellow, { x, kGameView.y, 8.0f, kStageHeight });
                g.DrawText(L"この先は準備中", x + 24.0f, kGameView.y + 150.0f, 20.0f, kYellow, Align::Left, true);
            }

            DrawCharacter(g, kGameView.x + player.x - cameraX, kGameView.y + player.y, player.isFacingRight,
                player.isOnGround && g_input.left != g_input.right);

            g.FillRect(kBackgroundColor, { kGameView.x + 12.0f, kGameView.y + 12.0f, 128.0f, 34.0f });
            g.FillCircle(kYellow, kGameView.x + 32.0f, kGameView.y + 29.0f, 9.0f);
            g.DrawText(std::format(L"コイン {}", world.GetCoinCount()), kGameView.x + 50.0f, kGameView.y + 16.0f, 17.0f, kTextColor, Align::Left, true);
        }

        if (scene == Scene::Fallen)
        {
            DrawMessage(g, kRed, L"床をすり抜けて、落下しました", L"床の当たり判定を登録する前に、プレイを始めたためです（R: やり直す）");
        }
        else if (scene == Scene::Failed)
        {
            const std::string& error = g_game->GetError(); // ASCIIの文字だけを使っている
            DrawMessage(g, kRed, L"ロードに失敗しました", std::wstring(error.begin(), error.end()) + L"（F: 失敗の再現をやめる）");
        }
        else if (world.HasReachedGoal())
        {
            DrawMessage(g, kGreen, L"ゴール！", std::format(L"コインを{}枚取りました（R: 最初から）", world.GetCoinCount()));
        }
        g.PopClip();
    }

    // ------------------------------------------------------------
    // 状態の表示
    // ------------------------------------------------------------
    void DrawStatus(Canvas& g)
    {
        g.FillRect(kPanelColor, kStatusPanel);
        const float left = kStatusPanel.x + 16.0f;
        const float right = kStatusPanel.x + kStatusPanel.width - 16.0f;
        g.DrawText(L"プレイ開始に必要な準備", left, 100.0f, 18.0f, kTextColor, Align::Left, true);

        const int required = g_game->GetRequiredSections();
        int visuals = 0;
        int collisions = 0;
        for (int i = 0; i < required; ++i)
        {
            visuals += g_game->GetSection(i).visualColumns;
            collisions += g_game->GetSection(i).collisionColumns;
        }

        struct Condition
        {
            const wchar_t* name;
            int value;
            int goal;
            const wchar_t* unit;
        };
        const std::array<Condition, 4> conditions = { {
            { L"ファイルの読み込み", std::min(g_game->GetReadCount(), required), required, L"区画" },
            { L"描画用の画像の作成", visuals, required * kSectionColumns, L"列" },
            { L"床と壁の当たり判定の登録", collisions, required * kSectionColumns, L"列" },
            { L"プレイヤーのスポーン", g_game->IsPlayerSpawned() ? 1 : 0, 1, L"人" },
        } };
        float y = 132.0f;
        for (const Condition& condition : conditions)
        {
            const bool isDone = condition.value == condition.goal;
            g.FillCircle(isDone ? kGreen : kSlotColor, left + 10.0f, y + 13.0f, 10.0f);
            if (isDone)
            {
                g.DrawLine(kBackgroundColor, left + 5.0f, y + 13.0f, left + 9.0f, y + 17.0f, 2.5f);
                g.DrawLine(kBackgroundColor, left + 9.0f, y + 17.0f, left + 15.0f, y + 8.0f, 2.5f);
            }
            g.DrawText(condition.name, left + 30.0f, y + 1.0f, 16.0f, isDone ? kTextColor : kSubTextColor);
            g.DrawText(std::format(L"{} / {} {}", condition.value, condition.goal, condition.unit), right, y + 1.0f, 16.0f,
                isDone ? kTextColor : kSubTextColor, Align::Right);
            y += 31.0f;
        }

        const bool isEnabled = g_game->IsInputEnabled();
        const Rect inputBox = { left, 264.0f, right - left, 42.0f };
        g.FillRect(isEnabled ? kGreen : kSlotColor, inputBox);
        g.DrawText(isEnabled ? L"ゲームプレイ入力: 有効" : L"ゲームプレイ入力: 無効", left + inputBox.width * 0.5f, inputBox.y + 8.0f, 18.0f,
            isEnabled ? kBackgroundColor : kSubTextColor, Align::Center, true);

        // ロード画面の長さの比較
        g.DrawText(L"ロード画面の長さ", left, 322.0f, 18.0f, kTextColor, Align::Left, true);
        const bool isLoading = g_game->GetScene() == Scene::Loading;
        auto seconds = g_loadingSeconds;
        if (isLoading)
        {
            seconds[static_cast<std::size_t>(g_mode)] = g_game->GetLoadingSeconds();
        }
        const double longest = std::max(*std::max_element(seconds.begin(), seconds.end()), 4.0);
        y = 354.0f;
        for (int i = 0; i < static_cast<int>(kModes.size()); ++i)
        {
            constexpr float kNameWidth = 130.0f;
            constexpr float kBarWidth = 150.0f;
            const double value = seconds[static_cast<std::size_t>(i)];
            const Color color = i == g_mode ? kTextColor : kSubTextColor;
            g.DrawText(kModes[static_cast<std::size_t>(i)].name, left, y, 16.0f, color, Align::Left, i == g_mode);
            g.FillRect(kSlotColor, { left + kNameWidth, y + 4.0f, kBarWidth, 16.0f });
            g.FillRect(kBlue, { left + kNameWidth, y + 4.0f, kBarWidth * static_cast<float>(value / longest), 16.0f });
            g.DrawText(value > 0.0 ? std::format(L"{:.2f} 秒", value) : std::wstring(L"－"), right, y, 16.0f, color, Align::Right, i == g_mode);
            y += 32.0f;
        }
        g.DrawText(L"1の短さは、準備を省いた結果です", left, 451.0f, 13.0f, kSubTextColor);
    }

    void DrawSections(Canvas& g)
    {
        g.FillRect(kPanelColor, kSectionPanel);
        g.DrawText(L"区画ごとの準備", kSectionPanel.x + 16.0f, kSectionPanel.y + 7.0f, 18.0f, kTextColor, Align::Left, true);
        g.FillRect(kBlue, { 400.0f, kSectionPanel.y + 13.0f, 14.0f, 14.0f });
        g.DrawText(L"ロード画面中に済ませた", 420.0f, kSectionPanel.y + 9.0f, 15.0f, kSubTextColor);
        g.FillRect(kYellow, { 620.0f, kSectionPanel.y + 13.0f, 14.0f, 14.0f });
        g.DrawText(L"プレイ開始後に行った", 640.0f, kSectionPanel.y + 9.0f, 15.0f, kSubTextColor);
        g.DrawText(L"区画1と2が開始エリア", kSectionPanel.x + kSectionPanel.width - 16.0f, kSectionPanel.y + 9.0f, 15.0f, kSubTextColor, Align::Right);

        constexpr float kGridLeft = 190.0f;
        constexpr float kCellWidth = 167.0f;
        constexpr float kGap = 6.0f;
        constexpr float kLaneHeight = 28.0f;
        const float laneTop = kSectionPanel.y + 76.0f;
        constexpr std::array<const wchar_t*, 3> kLaneNames = { L"読み込み", L"画像の作成", L"当たり判定" };
        for (std::size_t lane = 0; lane < kLaneNames.size(); ++lane)
        {
            g.DrawText(kLaneNames[lane], kSectionPanel.x + 16.0f, laneTop + static_cast<float>(lane) * (kLaneHeight + kGap) + 2.0f, 16.0f, kTextColor);
        }

        for (int i = 0; i < kSectionCount; ++i)
        {
            const Game::SectionProgress& section = g_game->GetSection(i);
            const float x = kGridLeft + static_cast<float>(i) * (kCellWidth + kGap);
            const bool isStartArea = i < Game::kStartAreaSections;
            g.DrawText(std::format(L"区画{}", i + 1), x + kCellWidth * 0.5f, kSectionPanel.y + 42.0f, 16.0f,
                isStartArea ? kTextColor : kSubTextColor, Align::Center, isStartArea);

            struct Lane
            {
                float rate;
                bool isAfterStart;
            };
            const bool isRead = i < g_game->GetReadCount();
            const std::array<Lane, 3> lanes = { {
                { isRead ? 1.0f : 0.0f, isRead && (section.isRead ? section.isReadAfterStart : g_game->GetScene() != Scene::Loading) },
                { static_cast<float>(section.visualColumns) / kSectionColumns, section.isVisualAfterStart },
                { static_cast<float>(section.collisionColumns) / kSectionColumns, section.isCollisionAfterStart },
            } };
            for (std::size_t lane = 0; lane < lanes.size(); ++lane)
            {
                const Rect slot = { x, laneTop + static_cast<float>(lane) * (kLaneHeight + kGap), kCellWidth, kLaneHeight };
                g.FillRect(kSlotColor, slot);
                g.FillRect(lanes[lane].isAfterStart ? kYellow : kBlue, { slot.x, slot.y, slot.width * lanes[lane].rate, slot.height });
                if (lane == 0 && !g_game->HasError() && g_game->IsReading(i))
                {
                    g.DrawText(L"読み込み中", slot.x + slot.width * 0.5f, slot.y + 3.0f, 14.0f, kTextColor, Align::Center);
                }
            }
        }

        // プレイヤーの位置
        const Scene scene = g_game->GetScene();
        if (scene == Scene::Playing || scene == Scene::Fallen)
        {
            const float position = (g_game->GetWorld().GetPlayer().x + Player::kWidth * 0.5f) / kSectionWidth;
            const float index = std::floor(position);
            const float x = kGridLeft + index * (kCellWidth + kGap) + (position - index) * kCellWidth;
            g.FillCircle(Rgb(255, 120, 110), x, laneTop - 7.0f, 5.0f);
            g.DrawLine(Rgb(255, 120, 110), x, laneTop - 7.0f, x, laneTop + 3.0f * kLaneHeight + 2.0f * kGap, 2.0f);
        }
    }

    void DrawScene(Canvas& g)
    {
        // 描画先を作り直したときは、ビットマップも作り直す
        if (g_canvasGeneration != g.GetGeneration())
        {
            g_canvasGeneration = g.GetGeneration();
            g_bitmaps = {};
        }

        g.DrawText(L"ロード画面中に何を済ませるか", kMargin, 10.0f, 29.0f, kTextColor, Align::Left, true);
        g.DrawText(kModes[static_cast<std::size_t>(g_mode)].note, kMargin, 56.0f, 17.0f, kSubTextColor);
        for (int i = 0; i < static_cast<int>(kModes.size()); ++i)
        {
            const Rect tab = { 744.0f + static_cast<float>(i) * 168.0f, 16.0f, 160.0f, 34.0f };
            const bool isSelected = i == g_mode;
            g.FillRect(isSelected ? kTextColor : kPanelColor, tab);
            g.DrawText(kModes[static_cast<std::size_t>(i)].name, tab.x + tab.width * 0.5f, tab.y + 5.0f, 16.0f,
                isSelected ? kBackgroundColor : kSubTextColor, Align::Center, true);
        }
        g.DrawText(std::format(L"1区画の読み込みに加える待機: {} ms", kDelays[g_delayIndex]), kCanvasWidth - kMargin, 57.0f, 16.0f,
            kTextColor, Align::Right, true);

        DrawGameView(g);
        DrawStatus(g);
        DrawSections(g);
        g.DrawText(L"← →: 移動　Space: ジャンプ　1 / 2 / 3: 始め方　R: やり直す　D: 待機（400 / 3000 / 100 ms）　F: 読み込みの失敗　C: 当たり判定の表示　Esc: 終了",
            kMargin, 684.0f, 15.0f, kSubTextColor);
    }

    void OnPaint(HWND hwnd)
    {
        PAINTSTRUCT ps;
        BeginPaint(hwnd, &ps);
        if (g_canvas.Begin(hwnd, kBackgroundColor))
        {
            DrawScene(g_canvas);
            g_canvas.End();
        }
        EndPaint(hwnd, &ps);
    }

    // ------------------------------------------------------------
    // ウィンドウ
    // ------------------------------------------------------------
    LRESULT CALLBACK WindowProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam)
    {
        switch (message)
        {
        case WM_KEYDOWN:
        case WM_KEYUP:
            OnKey(hwnd, wParam, message == WM_KEYDOWN, (HIWORD(lParam) & KF_REPEAT) != 0);
            return 0;
        case WM_KILLFOCUS:
            g_input = {}; // 離したことが伝わらないので、押していない状態に戻す
            return 0;
        case WM_PAINT:
            OnPaint(hwnd);
            return 0;
        case WM_ERASEBKGND:
            return 1; // 背景も描画処理で塗るので消去しない
        case WM_DESTROY:
            PostQuitMessage(0);
            return 0;
        }
        return DefWindowProcW(hwnd, message, wParam, lParam);
    }

    HWND CreateMainWindow(HINSTANCE instance)
    {
        WNDCLASSEXW wc = { sizeof(wc) };
        wc.style = CS_HREDRAW | CS_VREDRAW;
        wc.lpfnWndProc = WindowProc;
        wc.hInstance = instance;
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.lpszClassName = L"LoadingScreenSampleWindow";
        if (!RegisterClassExW(&wc))
        {
            return nullptr;
        }

        // 描画領域が1280x720 (画面の拡大率を考慮) になるウィンドウサイズを求める
        const UINT dpi = GetDpiForSystem();
        RECT rect = { 0, 0,
            MulDiv(static_cast<int>(kCanvasWidth), static_cast<int>(dpi), 96),
            MulDiv(static_cast<int>(kCanvasHeight), static_cast<int>(dpi), 96) };
        AdjustWindowRectExForDpi(&rect, WS_OVERLAPPEDWINDOW, FALSE, 0, dpi);

        return CreateWindowExW(0, wc.lpszClassName, L"ロード画面中に何を済ませるか", WS_OVERLAPPEDWINDOW,
            CW_USEDEFAULT, CW_USEDEFAULT, rect.right - rect.left, rect.bottom - rect.top,
            nullptr, nullptr, instance, nullptr);
    }

    // 実行ファイルと同じ場所にある stage フォルダー
    std::filesystem::path GetStageFolder()
    {
        std::array<wchar_t, 32768> path = {};
        GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
        return std::filesystem::path(path.data()).parent_path() / L"stage";
    }

    int RunMainLoop(HWND hwnd)
    {
        auto previous = Game::Clock::now();
        double remaining = 0.0;
        while (true)
        {
            MSG msg;
            while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE))
            {
                if (msg.message == WM_QUIT)
                {
                    g_game.reset();
                    return static_cast<int>(msg.wParam);
                }
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            }

            // ディスプレイの更新頻度によらず、1/60秒ごとにゲームを進める
            const auto now = Game::Clock::now();
            remaining = std::min(remaining + std::chrono::duration<double>(now - previous).count(), 0.1);
            previous = now;
            while (remaining >= Game::kDeltaTime)
            {
                UpdateGame();
                remaining -= Game::kDeltaTime;
            }

            InvalidateRect(hwnd, nullptr, FALSE);
            UpdateWindow(hwnd);

            // 画面の更新タイミングまで待つ
            if (FAILED(DwmFlush()))
            {
                Sleep(16);
            }
        }
    }
}

int WINAPI wWinMain(_In_ HINSTANCE instance, _In_opt_ HINSTANCE, _In_ PWSTR, _In_ int showCommand)
{
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

    if (!g_canvas.Initialize())
    {
        return 1;
    }
    g_stageFolder = GetStageFolder();

    const HWND hwnd = CreateMainWindow(instance);
    if (!hwnd)
    {
        return 1;
    }
    RestartGame();
    ShowWindow(hwnd, showCommand);
    return RunMainLoop(hwnd);
}
