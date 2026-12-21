#ifndef STI_ENGINE_SEQUENCERETENTION_H
#define STI_ENGINE_SEQUENCERETENTION_H

#include <sti/device/PersistenceManager.h>
#include <atomic>
#include <mutex>

namespace STI::Engine {

class SequenceCollection;
class SequenceRetention;
class ShotRepository;

// Duplicate mutable measurement metadata and optionally copy binary payloads for parallel callbacks.
std::shared_ptr<ShotResult> copySequenceShot(const ShotResult& source, bool privatePayload = false);

using FileSizes = std::map<std::string, uintmax_t>;

struct SequenceAccess {
    // Metadata outlives the reservation so cached and durable loads can
    // still check integrity without retaining any shot or repository.
    std::mutex sizesMutex;
    std::map<ShotID, FileSizes> savedSizes;
    void verify(const ShotID& id, const FileSizes& files);

    std::function<std::shared_ptr<ShotResult>(const ShotID&)> partnerRead;
    std::weak_ptr<Device::PersistenceManager> owner;
    std::weak_ptr<SequenceInputs> inputs;
    enum class Failure { None, Runs, Bytes };
    std::atomic<Failure> failure{Failure::None};
};

// Only the scheduler, registered consumers and in-flight loads own this handle.
// Keeping a copy of the final metadata alone never extends the reservation.
class SequenceInputs : public std::enable_shared_from_this<SequenceInputs> {
public:
    SequenceInputs(std::shared_ptr<SequenceRetention> registry, const SequenceID& id)
        : registry(std::move(registry)), id(id) {}
    std::shared_ptr<SequenceCollection> collection(const PostProcessTarget& target);
    void sealCollections();
    void releaseCollection(uint64_t bytes);
    bool reserveCollection(uint64_t bytes);
    ~SequenceInputs();
    SequenceInputs(const SequenceInputs&) = delete;
    SequenceInputs& operator=(const SequenceInputs&) = delete;

private:
    std::mutex collectionMutex;
    std::map<PostProcessTarget, std::shared_ptr<SequenceCollection>> collections;
    friend class SequenceResult;
    std::shared_ptr<SequenceRetention> registry;
    SequenceID id;
};

class SequenceRetention : public std::enable_shared_from_this<SequenceRetention> {
public:
    SequenceRetention(size_t runs, uint64_t bytes) : maxRuns(runs), maxBytes(bytes) {}
    std::shared_ptr<SequenceInputs> begin(SequenceResult& result,
        const std::shared_ptr<Device::PersistenceManager>& owner);
    static std::shared_ptr<SequenceInputs> bindPartner(SequenceResult& view,
        std::function<std::shared_ptr<ShotResult>(const ShotID&)> read);
    void record(const ShotID& id, const std::shared_ptr<ShotResult>& shot,
        const std::shared_ptr<ShotRepository>& repository, const std::shared_ptr<ShotResult>& pin);
    bool contains(const ShotID& id);
    std::shared_ptr<ShotResult> find(const ShotID& id);
    void publish(const std::shared_ptr<const SequenceResult>& result);
    std::shared_ptr<const SequenceResult> snapshot(const SequenceID& id);
    Device::SequenceRetentionUsage usage();

private:
    friend class SequenceInputs;
    void release(const SequenceID& id);

    struct Entry {
        std::shared_ptr<ShotRepository> repository;
        std::shared_ptr<const ShotResult> shot;
    };
    struct Run {
        std::shared_ptr<SequenceAccess> access;
        std::shared_ptr<const SequenceResult> submission;
        uint64_t bytes = 0;
        std::map<ShotID, Entry> shots;
        std::shared_ptr<const SequenceResult> frozen;
    };
    std::mutex mutex;
    std::map<SequenceID, Run> runs;
    const size_t maxRuns;
    const uint64_t maxBytes;
    uint64_t retained = 0;
    uint64_t rejected = 0;
};

} // namespace STI::Engine
#endif
