// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "remote_engine_jobs.hpp"

#include <mutex>
#include <optional>
#include <thread>

#include "../audio/io/AudioIOControl.hpp"
#include "../engine/AudioEngine.hpp"

namespace magda::remote {
namespace {

class RenderWork final : public std::enable_shared_from_this<RenderWork> {
  public:
    RenderWork(std::unique_ptr<OfflineRenderSession> session,
               std::unique_ptr<OfflineRenderTask> task, std::shared_ptr<std::atomic_bool> cancelled,
               EngineJobSource::ProgressCallback onProgress,
               EngineJobSource::CompletionCallback onComplete, std::function<void()> onReleased)
        : session_(std::move(session)),
          task_(std::move(task)),
          cancelled_(std::move(cancelled)),
          onProgress_(std::move(onProgress)),
          onComplete_(std::move(onComplete)),
          onReleased_(std::move(onReleased)) {}

    ~RenderWork() {
        cancelAndJoin();
    }

    void start() {
        const auto self = shared_from_this();
        worker_ = std::thread([self] {
            const auto rendered = self->task_->run(
                [cancelled = self->cancelled_] {
                    return cancelled && cancelled->load(std::memory_order_acquire);
                },
                [progress = self->onProgress_](float value) {
                    if (progress)
                        progress(value);
                });
            const auto cancelled =
                self->cancelled_ && self->cancelled_->load(std::memory_order_acquire);
            const EngineJobResult result{cancelled || rendered.error.equalsIgnoreCase("cancelled")
                                             ? EngineJobResultStatus::Cancelled
                                         : rendered.success ? EngineJobResultStatus::Succeeded
                                                            : EngineJobResultStatus::Failed};
            {
                const std::scoped_lock lock(self->mutex_);
                self->result_ = result;
            }
            const std::weak_ptr<RenderWork> weak = self;
            const auto deliver = [weak] {
                if (const auto work = weak.lock())
                    work->deliver();
            };
            if (juce::MessageManager::getInstanceWithoutCreating() == nullptr ||
                !juce::MessageManager::callAsync(deliver))
                deliver();
        });
    }

    void cancelAndJoin() {
        if (cancelled_)
            cancelled_->store(true, std::memory_order_release);
        if (!worker_.joinable())
            return;
        if (worker_.get_id() == std::this_thread::get_id())
            worker_.detach();
        else
            worker_.join();
    }

    void abandon() {
        cancelAndJoin();
        const std::scoped_lock lock(mutex_);
        delivered_ = true;
        task_.reset();
        session_.reset();
        onComplete_ = {};
        onReleased_ = {};
    }

  private:
    void deliver() {
        EngineJobSource::CompletionCallback complete;
        std::function<void()> released;
        EngineJobResult result;
        {
            const std::scoped_lock lock(mutex_);
            if (delivered_ || !result_)
                return;
            delivered_ = true;
            result = *result_;
            task_.reset();
            session_.reset();
            complete = std::move(onComplete_);
            released = std::move(onReleased_);
        }
        if (complete)
            complete(result);
        if (released)
            released();
    }

    std::unique_ptr<OfflineRenderSession> session_;
    std::unique_ptr<OfflineRenderTask> task_;
    std::shared_ptr<std::atomic_bool> cancelled_;
    EngineJobSource::ProgressCallback onProgress_;
    EngineJobSource::CompletionCallback onComplete_;
    std::function<void()> onReleased_;
    std::thread worker_;
    std::mutex mutex_;
    std::optional<EngineJobResult> result_;
    bool delivered_ = false;
};

class FileTask final : public std::enable_shared_from_this<FileTask> {
  public:
    FileTask(std::function<void()> work, std::shared_ptr<std::atomic_bool> cancelled,
             std::function<void()> onComplete, std::function<void(const FileTask*)> onReleased)
        : work_(std::move(work)),
          cancelled_(std::move(cancelled)),
          onComplete_(std::move(onComplete)),
          onReleased_(std::move(onReleased)) {}

    ~FileTask() {
        abandon();
    }

    void start() {
        const auto self = shared_from_this();
        worker_ = std::thread([self] {
            self->work_();
            const std::weak_ptr<FileTask> weak = self;
            const auto deliver = [weak] {
                if (const auto task = weak.lock())
                    task->deliver();
            };
            if (juce::MessageManager::getInstanceWithoutCreating() == nullptr ||
                !juce::MessageManager::callAsync(deliver))
                deliver();
        });
    }

    void abandon() {
        if (cancelled_)
            cancelled_->store(true, std::memory_order_release);
        if (worker_.joinable()) {
            if (worker_.get_id() == std::this_thread::get_id())
                worker_.detach();
            else
                worker_.join();
        }
        const std::scoped_lock lock(mutex_);
        delivered_ = true;
        onComplete_ = {};
        onReleased_ = {};
    }

  private:
    void deliver() {
        std::function<void()> complete;
        std::function<void(const FileTask*)> released;
        {
            const std::scoped_lock lock(mutex_);
            if (delivered_)
                return;
            delivered_ = true;
            complete = std::move(onComplete_);
            released = std::move(onReleased_);
        }
        if (worker_.joinable() && worker_.get_id() != std::this_thread::get_id())
            worker_.join();
        if (complete)
            complete();
        if (released)
            released(this);
    }

    std::function<void()> work_;
    std::shared_ptr<std::atomic_bool> cancelled_;
    std::function<void()> onComplete_;
    std::function<void(const FileTask*)> onReleased_;
    std::thread worker_;
    std::mutex mutex_;
    bool delivered_ = false;
};

class LiveEngineJobSource final : public EngineJobSource,
                                  public std::enable_shared_from_this<LiveEngineJobSource> {
  public:
    explicit LiveEngineJobSource(AudioEngine& engine) : engine_(engine) {}

    ~LiveEngineJobSource() override {
        shutdown();
    }

    EngineJobStartStatus renderRange(OfflineRenderRequest request,
                                     std::shared_ptr<std::atomic_bool> cancelled,
                                     ProgressCallback onProgress,
                                     CompletionCallback onComplete) override {
        const std::scoped_lock lock(mutex_);
        if (shutdown_)
            return EngineJobStartStatus::Unavailable;
        if (render_ != nullptr || capture_.active || measure_ != nullptr)
            return EngineJobStartStatus::Busy;
        auto session = engine_.createOfflineRenderSession(false);
        if (session == nullptr)
            return EngineJobStartStatus::Unavailable;
        auto task = session->createTask(request);
        if (task == nullptr)
            return EngineJobStartStatus::Failed;

        const std::weak_ptr<LiveEngineJobSource> weak = shared_from_this();
        render_ =
            std::make_shared<RenderWork>(std::move(session), std::move(task), std::move(cancelled),
                                         std::move(onProgress), std::move(onComplete), [weak] {
                                             if (const auto source = weak.lock()) {
                                                 const std::scoped_lock sourceLock(source->mutex_);
                                                 source->render_.reset();
                                             }
                                         });
        render_->start();
        return EngineJobStartStatus::Started;
    }

    EngineJobStartStatus freezeTrack(TrackId trackId, std::shared_ptr<std::atomic_bool> cancelled,
                                     ProgressCallback onProgress, CompletionCallback onComplete,
                                     juce::String& refusal) override {
        const auto plan = engine_.planTrackFreeze(trackId);
        if (plan.request == nullptr) {
            refusal = plan.refusal;
            return EngineJobStartStatus::Unsupported;
        }
        auto* engine = &engine_;
        const auto request = plan.request;
        return renderRange(
            *request, std::move(cancelled), std::move(onProgress),
            [engine, trackId, request, onComplete = std::move(onComplete)](EngineJobResult result) {
                // Delivered on the message thread, where the model is written.
                if (result.status == EngineJobResultStatus::Succeeded)
                    engine->adoptTrackFreeze(trackId, *request);
                else
                    request->destination.deleteFile();
                if (onComplete)
                    onComplete(result);
            });
    }

    EngineJobStartStatus startMasterCapture(const juce::String& jobId,
                                            const juce::String& ownerClientId,
                                            const MasterCaptureRequest& request) override {
        const std::scoped_lock lock(mutex_);
        if (shutdown_)
            return EngineJobStartStatus::Unavailable;
        if (capture_.active || render_ != nullptr || measure_ != nullptr)
            return EngineJobStartStatus::Busy;
        auto temporary = std::make_shared<juce::TemporaryFile>(request.destination);
        auto internalRequest = request;
        internalRequest.destination = temporary->getFile();
        const auto started = engine_.startMasterCapture(internalRequest);
        switch (started) {
            case MasterCaptureStartStatus::Started:
                captureFile_ = std::move(temporary);
                captureRequest_ = request;
                capture_ = {.supported = true,
                            .active = true,
                            .failed = false,
                            .jobId = jobId,
                            .ownerClientId = ownerClientId,
                            .format = request.format};
                return EngineJobStartStatus::Started;
            case MasterCaptureStartStatus::Unsupported:
                return EngineJobStartStatus::Unsupported;
            case MasterCaptureStartStatus::Busy:
                return EngineJobStartStatus::Busy;
            case MasterCaptureStartStatus::Unavailable:
                return EngineJobStartStatus::Unavailable;
            case MasterCaptureStartStatus::Failed:
                return EngineJobStartStatus::Failed;
        }
        return EngineJobStartStatus::Failed;
    }

    EngineJobStartStatus measureMix(daw::audio::OfflineMixAnalysis::Request request,
                                    std::shared_ptr<std::atomic_bool> cancelled,
                                    std::function<void(double, const juce::String&)> onProgress,
                                    std::function<void(MixMeasureOutcome)> onComplete) override {
        if (cancelled == nullptr)
            cancelled = std::make_shared<std::atomic_bool>(false);
        auto measure = std::make_shared<MixMeasure>();
        measure->cancelled = cancelled;
        measure->onComplete = std::move(onComplete);
        {
            const std::scoped_lock lock(mutex_);
            if (shutdown_)
                return EngineJobStartStatus::Unavailable;
            if (render_ != nullptr || capture_.active || measure_ != nullptr)
                return EngineJobStartStatus::Busy;
            if (!engine_.hasActiveEdit())
                return EngineJobStartStatus::Unavailable;
            measure_ = measure;
        }
        // Outside the lock: start() reports a refusal synchronously, through the completion.
        const std::weak_ptr<LiveEngineJobSource> weak = shared_from_this();
        daw::audio::OfflineMixAnalysis::start(
            engine_, std::move(request), std::move(onProgress),
            [weak, measure, cancelled](const daw::audio::OfflineMixAnalysis::Result& result) {
                MixMeasureOutcome outcome;
                if (cancelled->load(std::memory_order_acquire))
                    outcome.status = EngineJobResultStatus::Cancelled;
                else if (result.hasError || !measure->data)
                    outcome.error = result.error.empty() ? juce::String("the mix was not measured")
                                                         : juce::String(result.error);
                else
                    outcome = {EngineJobResultStatus::Succeeded, std::move(*measure->data), {}};
                std::function<void(MixMeasureOutcome)> complete;
                if (const auto source = weak.lock()) {
                    const std::scoped_lock lock(source->mutex_);
                    if (source->measure_ == measure)
                        source->measure_.reset();
                    complete = std::move(measure->onComplete);
                }
                if (complete)
                    complete(std::move(outcome));
            },
            [measure](MixAnalysisData data) { measure->data = std::move(data); }, cancelled);
        return EngineJobStartStatus::Started;
    }

    MasterCaptureResult stopMasterCapture(const juce::String& jobId) override {
        const std::scoped_lock lock(mutex_);
        if (!capture_.active || capture_.jobId != jobId)
            return {false, "Master capture is not active"};
        auto result = engine_.stopMasterCapture();
        if (result.success && captureFile_ != nullptr &&
            captureFile_->getTargetFile().existsAsFile() && !captureRequest_.overwriteExisting)
            result = {false, "Master capture destination now exists"};
        if (result.success &&
            (captureFile_ == nullptr || !captureFile_->overwriteTargetFileWithTemporary()))
            result = {false, "Master capture could not be finalised"};
        captureFile_.reset();
        captureRequest_ = {};
        capture_ = {.supported = engine_.masterCaptureState().supported};
        return result;
    }

    void cancelMasterCapture(const juce::String& jobId) override {
        const std::scoped_lock lock(mutex_);
        if (!capture_.active || capture_.jobId != jobId)
            return;
        engine_.cancelMasterCapture();
        captureFile_.reset();
        captureRequest_ = {};
        capture_ = {.supported = engine_.masterCaptureState().supported};
    }

    RecentCaptureResult captureRecentMaster(int bars) override {
        return engine_.captureRecentMaster(bars);
    }

    RecentPasses recentPasses() const override {
        return engine_.recentPasses();
    }

    bool readRecent(std::int64_t first, std::int64_t frames,
                    juce::AudioBuffer<float>& out) const override {
        return engine_.readRecent(first, frames, out);
    }

    double deviceSampleRate() const override {
        auto* io = engine_.getAudioIO();
        if (io == nullptr)
            return 0.0;
        const auto status = io->status();
        return status.deviceOpen ? status.sampleRate : 0.0;
    }

    EngineJobStartStatus runFileTask(std::function<void()> work,
                                     std::shared_ptr<std::atomic_bool> cancelled,
                                     std::function<void()> onComplete) override {
        const std::scoped_lock lock(mutex_);
        if (shutdown_)
            return EngineJobStartStatus::Unavailable;
        if (fileTasks_.size() >= kMaxFileTasks)
            return EngineJobStartStatus::Busy;
        const std::weak_ptr<LiveEngineJobSource> weak = shared_from_this();
        auto task = std::make_shared<FileTask>(
            std::move(work), std::move(cancelled), std::move(onComplete),
            [weak](const FileTask* done) {
                if (const auto source = weak.lock()) {
                    const std::scoped_lock sourceLock(source->mutex_);
                    std::erase_if(source->fileTasks_,
                                  [done](const auto& task) { return task.get() == done; });
                }
            });
        fileTasks_.push_back(task);
        task->start();
        return EngineJobStartStatus::Started;
    }

    MasterCaptureSnapshot masterCaptureStatus() const override {
        const std::scoped_lock lock(mutex_);
        auto result = capture_;
        const auto engineState = engine_.masterCaptureState();
        result.supported = engineState.supported;
        result.active = result.active && engineState.active;
        result.failed = engineState.failed;
        return result;
    }

    void shutdown() override {
        std::shared_ptr<RenderWork> render;
        std::vector<std::shared_ptr<FileTask>> fileTasks;
        {
            const std::scoped_lock lock(mutex_);
            if (shutdown_)
                return;
            shutdown_ = true;
            render = render_;
            fileTasks.swap(fileTasks_);
            // The analysis owns its thread; it stops at its next chunk and reports to no one.
            if (measure_ != nullptr) {
                measure_->cancelled->store(true, std::memory_order_release);
                measure_->onComplete = {};
            }
            if (capture_.active)
                engine_.cancelMasterCapture();
            captureFile_.reset();
            captureRequest_ = {};
            capture_ = {};
        }
        if (render != nullptr)
            render->abandon();
        for (const auto& task : fileTasks)
            task->abandon();
        const std::scoped_lock lock(mutex_);
        render_.reset();
    }

  private:
    AudioEngine& engine_;
    mutable std::mutex mutex_;
    static constexpr std::size_t kMaxFileTasks = 4;

    /// The measurement running, from start until its completion runs on the message thread.
    struct MixMeasure {
        std::shared_ptr<std::atomic_bool> cancelled;
        std::optional<MixAnalysisData> data;
        std::function<void(MixMeasureOutcome)> onComplete;
    };

    std::shared_ptr<RenderWork> render_;
    std::shared_ptr<MixMeasure> measure_;
    std::vector<std::shared_ptr<FileTask>> fileTasks_;
    std::shared_ptr<juce::TemporaryFile> captureFile_;
    MasterCaptureRequest captureRequest_;
    MasterCaptureSnapshot capture_;
    bool shutdown_ = false;
};

}  // namespace

std::shared_ptr<EngineJobSource> makeLiveEngineJobSource(AudioEngine& engine) {
    return std::make_shared<LiveEngineJobSource>(engine);
}

}  // namespace magda::remote
