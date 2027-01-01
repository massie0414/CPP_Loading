#pragma once

#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <exception>
#include <filesystem>
#include <future>
#include <memory>
#include <stdexcept>
#include <stop_token>
#include <string>
#include <utility>
#include <vector>

#include "Stage.h"
#include "World.h"

// どこまで済ませたら、ロード画面を閉じるか
enum class StartMode
{
    ReadOnly,  // 悪い例: 開始エリアのファイルを読み終えたら、すぐに始める
    StartArea, // 開始エリアの準備が終わったら始め、残りはプレイ中に準備する
    WholeStage, // ステージ全体の準備が終わったら始める
};

enum class Scene
{
    Loading,
    Playing,
    Fallen, // 床の当たり判定がなく、画面の下に落ちた
    Failed,
};

// ロードの進行と、プレイ開始の判断
class Game
{
public:
    using Clock = std::chrono::steady_clock;
    static constexpr float kDeltaTime = 1.0f / 60.0f;
    static constexpr int kStartAreaSections = 2;

    // 1区画の準備の進み具合
    struct SectionProgress
    {
        bool isRead = false;
        int visualColumns = 0;
        int collisionColumns = 0;
        // プレイ開始後に行った準備か
        bool isReadAfterStart = false;
        bool isVisualAfterStart = false;
        bool isCollisionAfterStart = false;

        bool IsReady() const
        {
            return isRead && visualColumns == kSectionColumns && collisionColumns == kSectionColumns;
        }
    };

    Game(std::filesystem::path folder, StartMode mode, std::chrono::milliseconds delay, bool simulateFailure)
        : folder_(std::move(folder)), mode_(mode), delay_(delay), startedAt_(Clock::now())
    {
        StartReading(0, mode == StartMode::WholeStage ? kSectionCount : kStartAreaSections, simulateFailure);
    }

    ~Game()
    {
        stop_.request_stop(); // 読み込みの途中でも、待たずに終われるようにする
    }

    Game(const Game&) = delete;
    Game& operator=(const Game&) = delete;

    // 1/60秒ごとに、メインスレッドで呼ぶ
    void Update(const Input& input)
    {
        if (!HasError())
        {
            try
            {
                UpdateLoading();
            }
            catch (const std::exception& error)
            {
                // プレイ中の失敗なら、その先の区画には進めないまま、プレイを続ける
                error_ = error.what();
                if (scene_ == Scene::Loading)
                {
                    scene_ = Scene::Failed;
                }
            }
        }

        if (isInputEnabled_)
        {
            world_->UpdatePlayer(input, GetWalkableRight(), kDeltaTime);
            world_->UpdateItems();
            if (world_->GetPlayer().y > kStageHeight + 200.0f)
            {
                isInputEnabled_ = false;
                scene_ = Scene::Fallen;
            }
        }
    }

    // 準備が終わっていない区画には入れない。入口の扉を閉じておく。
    float GetWalkableRight() const
    {
        for (int i = kStartAreaSections; i < kSectionCount; ++i)
        {
            if (!sections_[static_cast<std::size_t>(i)].IsReady())
            {
                return static_cast<float>(i) * kSectionWidth;
            }
        }
        return kStageWidth;
    }

    // ロード画面中に準備する区画の数
    int GetRequiredSections() const { return mode_ == StartMode::WholeStage ? kSectionCount : kStartAreaSections; }

    Scene GetScene() const { return scene_; }
    bool IsInputEnabled() const { return isInputEnabled_; }
    bool IsPlayerSpawned() const { return isPlayerSpawned_; }
    bool HasError() const { return !error_.empty(); }
    const std::string& GetError() const { return error_; }
    const World& GetWorld() const { return *world_; }
    const SectionProgress& GetSection(int section) const { return sections_[static_cast<std::size_t>(section)]; }

    // ワーカースレッドが読み終えた区画の数
    int GetReadCount() const { return readCount_; }
    bool IsReading(int section) const { return step_ == Step::Read && section == readCount_; }

    // ロード画面を出していた時間
    double GetLoadingSeconds() const
    {
        const Clock::time_point end = scene_ == Scene::Loading ? Clock::now() : loadingEndedAt_;
        return std::chrono::duration<double>(end - startedAt_).count();
    }

private:
    enum class Step
    {
        Read,
        CreateVisuals,
        RegisterCollision,
        Spawn,
        Begin,
        Finished,
    };

    void StartReading(int firstSection, int sectionCount, bool simulateFailure = false)
    {
        firstSection_ = firstSection;
        sectionCount_ = sectionCount;
        column_ = firstSection * kSectionColumns;
        step_ = Step::Read;
        pendingData_ = std::async(std::launch::async, ReadSections,
            ReadRequest{ folder_, firstSection, sectionCount, delay_, simulateFailure }, std::ref(readCount_), stop_.get_token());
    }

    // 1回の呼び出しで、1つの手順だけを進める。長い初期化で画面の更新を止めないため。
    void UpdateLoading()
    {
        switch (step_)
        {
        case Step::Read:
            // 終わるまで待たずに、終わったかどうかだけを確認する
            if (pendingData_.wait_for(std::chrono::milliseconds(0)) == std::future_status::ready)
            {
                ReceiveData(pendingData_.get()); // 読み込みに失敗していたら、ここで例外が投げられる
                step_ = Step::CreateVisuals;
                if (mode_ == StartMode::ReadOnly && scene_ == Scene::Loading)
                {
                    BeginGameplayTooEarly();
                }
            }
            break;

        case Step::CreateVisuals:
            world_->CreateVisualColumn(column_);
            ++CurrentSection().visualColumns;
            CurrentSection().isVisualAfterStart = scene_ != Scene::Loading;
            NextColumn(Step::RegisterCollision);
            break;

        case Step::RegisterCollision:
            world_->RegisterCollisionColumn(column_);
            ++CurrentSection().collisionColumns;
            CurrentSection().isCollisionAfterStart = scene_ != Scene::Loading;
            NextColumn(Step::Spawn);
            break;

        case Step::Spawn:
            if (!isPlayerSpawned_)
            {
                world_->SpawnPlayer();
                isPlayerSpawned_ = true;
            }
            step_ = Step::Begin;
            break;

        case Step::Begin:
            if (scene_ == Scene::Loading)
            {
                BeginGameplay();
            }
            // 残りの区画は、プレイ中に1つずつ準備する
            if (firstSection_ + sectionCount_ < kSectionCount)
            {
                StartReading(firstSection_ + sectionCount_, 1);
            }
            else
            {
                step_ = Step::Finished;
            }
            break;

        case Step::Finished:
            break;
        }
    }

    void ReceiveData(std::vector<SectionData> data)
    {
        for (int i = 0; i < sectionCount_; ++i)
        {
            world_->SetSection(firstSection_ + i, std::move(data[static_cast<std::size_t>(i)]));
            SectionProgress& section = sections_[static_cast<std::size_t>(firstSection_ + i)];
            section.isRead = true;
            section.isReadAfterStart = scene_ != Scene::Loading;
        }
    }

    // すべての条件がそろったときだけ、ゲームプレイ入力を有効にする
    void BeginGameplay()
    {
        for (int i = 0; i < GetRequiredSections(); ++i)
        {
            if (!sections_[static_cast<std::size_t>(i)].IsReady())
            {
                throw std::logic_error("The starting area is incomplete");
            }
        }
        if (!isPlayerSpawned_)
        {
            throw std::logic_error("The player is not spawned");
        }
        OpenGameplay();
    }

    // 悪い例: 読み込みが終わっただけで始める。床の当たり判定は、まだない。
    void BeginGameplayTooEarly()
    {
        world_->SpawnPlayerWithoutCheck();
        isPlayerSpawned_ = true;
        OpenGameplay();
    }

    void OpenGameplay()
    {
        loadingEndedAt_ = Clock::now();
        scene_ = Scene::Playing;
        isInputEnabled_ = true;
    }

    SectionProgress& CurrentSection()
    {
        return sections_[static_cast<std::size_t>(column_ / kSectionColumns)];
    }

    void NextColumn(Step nextStep)
    {
        ++column_;
        if (column_ == (firstSection_ + sectionCount_) * kSectionColumns)
        {
            column_ = firstSection_ * kSectionColumns;
            step_ = nextStep;
        }
    }

    std::filesystem::path folder_;
    StartMode mode_;
    std::chrono::milliseconds delay_;
    Clock::time_point startedAt_;
    Clock::time_point loadingEndedAt_;

    std::unique_ptr<World> world_ = std::make_unique<World>();
    std::array<SectionProgress, kSectionCount> sections_ = {};
    Scene scene_ = Scene::Loading;
    bool isPlayerSpawned_ = false;
    bool isInputEnabled_ = false;
    std::string error_;

    Step step_ = Step::Read;
    int firstSection_ = 0;
    int sectionCount_ = 0;
    int column_ = 0;

    // futureを最後に宣言し、最初に破棄する。破棄はワーカースレッドの終了を待つ。
    std::atomic<int> readCount_ = 0;
    std::stop_source stop_;
    std::future<std::vector<SectionData>> pendingData_;
};
