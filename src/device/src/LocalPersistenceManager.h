#ifndef STI_DEVICE_LOCALPERSISTENCEMANAGER_H
#define STI_DEVICE_LOCALPERSISTENCEMANAGER_H

#include <sti/device/DeviceCollection.h>
#include <sti/device/DeviceMessageListener.h>
#include <sti/device/DeviceMessage.h>
#include <sti/device/PersistenceManager.h>
#include <sti/engine/EventEngineScheduler.h>
#include <sti/engine/FullShotResult.h>
#include <sti/utils/SynchronizedMap.h>
#include <sti/utils/FileServer.h>

#include <sti/engine/ShotRepository.h>
#include "utils/OrderedBufferMap.h"
#include <sti/utils/Configuration.h>

#include <memory>
#include "SequenceRetention.h"
#include <mutex>


namespace STI
{
namespace Device
{

class DeviceID;
class PersistenceTarget;
class PersistenceTargetHolder;
class VersionManager;


class LocalPersistenceManager : public PersistenceManager,
                                public STI::Device::DeviceMessageListener<STI::Device::EngineSchedulerMessage>
{
public:

    LocalPersistenceManager(const DeviceID& deviceID, const STI::Utils::Configuration& config, const std::string& basePath, 
        const std::shared_ptr<STI::Utils::FileHolderFactory>& fileHolderFactory, 
        const std::shared_ptr<STI::Device::DeviceCollection>& collection,
        const std::shared_ptr<STI::Device::VersionManager>& versionManager);
    ~LocalPersistenceManager();

    std::shared_ptr<STI::Engine::SequenceInputs> beginSequenceInputs(
        STI::Engine::SequenceResult& result, const std::shared_ptr<PersistenceManager>& owner);
    SequenceRetentionUsage sequenceRetentionUsage() const override;

    bool findShot(const STI::Engine::ShotID& sid);

    bool getParseResult(const STI::Engine::ParseID& pid, std::shared_ptr<STI::Engine::ParseResult>& parseResult);
    bool getShotResult(const STI::Engine::ShotID& sid, std::shared_ptr<STI::Engine::ShotResult>& result);
    // Keep the displaced live plan alive until the caller releases its locks.
    [[nodiscard]] std::shared_ptr<STI::Engine::SequenceResult> cacheFinalSequence(
        const std::shared_ptr<const STI::Engine::SequenceResult>& result);
    bool getSequenceResult(const STI::Engine::SequenceID& id, std::shared_ptr<STI::Engine::SequenceResult>& sequenceResult);

    bool saveShot(const STI::Engine::ShotID& sid, const std::shared_ptr<STI::Engine::FullShotResult>& fullShotResult, bool isOwner);
    bool saveSequenceParseResult(const STI::Engine::ParseID& pid, const std::shared_ptr<STI::Engine::ParseResult>& parseResult, const STI::Engine::EngineJobStatus& parseStatus, bool isOwner);

    STI::Engine::ShotResultRecord transferResults(const std::shared_ptr<STI::Engine::ResultsCollector>& resultsCollector);

    bool getMeasurements(const STI::Engine::ShotID& sid, std::shared_ptr<STI::Engine::MeasurementMap>& measurements);

	void setFileHolderFactory(const std::shared_ptr<STI::Utils::FileHolderFactory>& factory);
    void setVirtualFileServerFactory(const std::shared_ptr<STI::Utils::VirtualFileServerFactory>& factory);

    void setResultsCollectorFactory(const std::shared_ptr<STI::Engine::ResultsCollectorFactory>& factory);
    
    void setFileServer(const std::shared_ptr<STI::Utils::FileServer>& server);
    bool getFileServer(std::shared_ptr<STI::Utils::FileServer>& server);

    std::shared_ptr<STI::Utils::VirtualFileServer> makeVirtualFileServer();
    std::shared_ptr<ImportedFile> importFile(
        const STI::Utils::FileID& sourceID,
        const std::shared_ptr<STI::Utils::FileServer>& sourceServer,
        const ImportFileOptions& options = ImportFileOptions());
    bool releaseImportedFile(const std::string& importID);

    std::shared_ptr<STI::Utils::FileHolder> makeFileHolder(const std::string& path, const std::string& filename);
    std::shared_ptr<STI::Utils::FileHolder> makeVirtualFileHolder(const STI::Utils::FileID& fileID);
    std::shared_ptr<STI::Utils::FileHolder> makeVirtualFileHolder(const std::shared_ptr<STI::Utils::VirtualFileHolder>& backingHolder);

    void addSequence(const std::shared_ptr<STI::Engine::SequenceResult>& sequenceResult);
    bool updateSequence(const STI::Engine::SequenceEntryID& id, const STI::Engine::ShotID& shotID, const STI::Engine::EngineJobStatus& shotStatus, bool isOwner);
    bool saveSequence(const std::shared_ptr<STI::Engine::SequenceResult>& sequenceResult, bool isOwner);

    void addPersistenceDelegate(const DeviceID& id, const std::shared_ptr<PersistenceManager>& manager, unsigned priority);
    void removePersistenceDelegate(const DeviceID& id);

    void setShotRepository(const std::shared_ptr<STI::Engine::ShotRepository>& repo);
    bool getShotRepository(std::shared_ptr<STI::Engine::ShotRepository>& repo);

    void attachEngineScheduler(const std::shared_ptr<STI::Engine::EventEngineScheduler>& scheduler);
    void addPersistenceTarget(const std::shared_ptr<PersistenceTarget>& target);
    void loadPersistenceTargets();
    void closePersistenceTargets();

    std::string getBasePath() const override;
    std::string getTemporaryPath() const override;

    static std::string makeBasePath(const std::string& rootPath, const std::string& deviceID, bool autocreate = true);

    //log files
    bool getLogBasePath(const STI::Utils::TimeStamp& timestamp, std::string& logBasePath);  //for date in timestamp
    bool getLogBasePath(const STI::Utils::TimeStamp& timestamp, const DeviceID& deviceID, std::string& logBasePath);  //for date in timestamp
    bool makeLogPath(const STI::Utils::TimeStamp& timestamp, std::string& logPath);
    bool makeLogPath(const STI::Utils::TimeStamp& timestamp, const DeviceID& deviceID, std::string& logPath);

private:
    std::shared_ptr<STI::Engine::SequenceRetention> retention;
    struct ImportRegistryState;

    void handleMessage(const std::shared_ptr<STI::Device::EngineSchedulerMessage>& mess);

    bool findShotLocal(const STI::Engine::ShotID& sid);
    bool getShotLocal(const STI::Engine::ShotID& sid, std::shared_ptr<STI::Engine::ShotResult>& result);
    bool saveShotLocal(const STI::Engine::ShotID& sid, const std::shared_ptr<STI::Engine::FullShotResult>& shotResult, bool isOwner);

    bool getParseResultLocal(const STI::Engine::ParseID& pid, std::shared_ptr<STI::Engine::ParseResult>& parseResult);
    bool findBufferedParseResult(const STI::Engine::ParseID& pid, STI::Engine::ShotID& sid);

    bool getSequenceLocal(const STI::Engine::SequenceID& seqid, std::shared_ptr<STI::Engine::SequenceResult>& sequenceResult);
    bool updateSequenceLocal(const STI::Engine::SequenceEntryID& id, const STI::Engine::ShotID& shotID, const STI::Engine::EngineJobStatus& shotStatus, bool isOwner);
    bool saveSequenceLocal(const std::shared_ptr<STI::Engine::SequenceResult>& sequenceResult, bool isOwner);

    STI::Engine::ShotResultRecord transferResults(const std::shared_ptr<STI::Engine::ResultsCollector>& resultsCollector, 
                         const std::shared_ptr<STI::Engine::ShotResult>& shotResult, bool transferDependents);
    static bool releaseImportedFileRecord(
        const std::shared_ptr<ImportRegistryState>& registry,
        const std::string& importID);

    bool addToBuffer(const std::shared_ptr<STI::Engine::FullShotResult>& shotResult);
    bool addToBuffer(const std::shared_ptr<STI::Engine::SequenceResult>& sequenceResult);

    void transferParseResult(std::shared_ptr<STI::Engine::ParseResult> parseResult, const std::string& timingPath);

    bool getResultsPaths(const STI::Engine::ShotID& sid, STI::Engine::ResultsPaths& resultsPaths);


    std::shared_ptr<STI::Engine::ShotRepository> defaultRepository;
    std::shared_ptr<STI::Engine::ShotRepository> shotRepository;
    std::shared_ptr<STI::Engine::ShotRepository> transientRepository;

    STI::Utils::OrderedBufferMap<STI::Engine::ShotID, std::shared_ptr<STI::Engine::FullShotResult>> resultBuffer;     //for temporary storage, before serializing to default repo or saving
    std::mutex sequenceCacheMutex;
    STI::Utils::OrderedBufferMap<STI::Engine::SequenceID, std::shared_ptr<STI::Engine::SequenceResult>> sequenceBuffer;
    STI::Utils::OrderedBufferMap<STI::Engine::SequenceID, std::shared_ptr<const STI::Engine::SequenceResult>> finalSequences;

    STI::Utils::SynchronizedMap<unsigned, DeviceID> delegatePriorities;
    STI::Utils::SynchronizedMap<DeviceID, std::shared_ptr<PersistenceManager>> delegates;

    std::weak_ptr<STI::Engine::EventEngineScheduler> eventEngineScheduler;

    std::shared_ptr<STI::Engine::ResultsCollectorFactory> resultsCollectorFactory;
    std::shared_ptr<STI::Utils::FileHolderFactory> fileHolderFactory;
    std::shared_ptr<STI::Utils::FileServer> fileServer;
    std::shared_ptr<STI::Device::DeviceCollection> deviceCollection;
    std::shared_ptr<STI::Device::VersionManager> versionManager;

    std::vector<std::shared_ptr<PersistenceTargetHolder>> persistenceTargetHolders;
    bool persistenceTargetsClosed = false;

    std::shared_ptr<STI::Utils::VirtualFileServerFactory> virtualFileServerFactory;
    std::shared_ptr<ImportRegistryState> importRegistry;

    DeviceID localDeviceID;
    std::string basePath;
    std::size_t importMaxBytes;
};


} //Device
} //STI

#endif
