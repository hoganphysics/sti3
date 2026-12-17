#include "LocalPersistenceManager.h"

#include <sti/utils/Configuration.h>
#include <sti/device/DeviceID.h>
#include <sti/device/VersionManager.h>

#include <sti/engine/EventEngineJob.h>
#include <sti/engine/EventEngineScheduler.h>
#include <sti/engine/FullShotResult.h>
#include <sti/engine/ParseResult.h>
#include <sti/engine/RawEvent.h>
#include <sti/engine/ShotResult.h>
#include <sti/engine/StackTraceData.h>
#include <sti/engine/StackTraceResult.h>

#include <sti/utils/Image.h>
#include <sti/utils/FileServer.h>
#include <sti/utils/VirtualFileHolder.h>
#include <sti/utils/utils.h>

#include "CompositeFileServer.h"
#include "EventEngine.h"
#include "EventEngineDependencyTree.h"
#include "LocalResultsCollector.h"
#include "LocalResultsCollectorFactory.h"
#include "PersistenceTarget.h"
#include "PersistenceTargetHolder.h"
#include "ResultsDocumenter.h"
#include "SerializedRepository.h"
#include "TransientRepository.h"
#include "LocalFileServer.h"

#include <filesystem>
#include <map>
#include <sstream>
#include <system_error>
#include <vector>
namespace fs = std::filesystem;

using STI::Device::LocalPersistenceManager;
using STI::Device::PersistenceTarget;
using STI::Device::PersistenceTargetHolder;
using STI::Engine::ResultsCollector;
using STI::Engine::LocalResultsCollector;
using STI::Device::DeviceID;
using STI::Engine::EventEngineDependencyTree;
using STI::Engine::ResultsDocumenter;
using STI::Engine::ResultsPaths;
using STI::Engine::ShotRepository;
using STI::Engine::ResultTicket;
using STI::Engine::ShotID;
using STI::Engine::ShotResult;
using STI::Engine::ShotResultStatus;
using STI::Engine::SerializedRepository;
using STI::Engine::TransientRepository;
using STI::Engine::ShotResultRecord;
using STI::Engine::FullShotResult;
using STI::Engine::ParseResult;
using STI::Utils::Configuration;
using STI::Engine::ShotType;

namespace
{
constexpr unsigned defaultImportMaxBytes = 10u * 1024u * 1024u;

struct ImportedFileRecord
{
    STI::Utils::FileID fileID;
    std::shared_ptr<STI::Utils::FileHolder> holder;
    std::shared_ptr<STI::Utils::FileServer> fileServer;
    bool deletePhysicalFile = false;
    bool released = false;
};

std::string sourceFilenameHint(const STI::Utils::FileID& sourceID)
{
    fs::path sourceFilename = sourceID.filename.empty() ? "imported-file" : sourceID.filename;
    auto filename = sourceFilename.filename().string();
    return filename.empty() ? "imported-file" : filename;
}

std::string importFilenameForIndex(const STI::Utils::FileID& sourceID, unsigned long long index)
{
    fs::path filename = sourceFilenameHint(sourceID);
    auto stem = filename.stem().string();
    if (stem.empty()) {
        stem = "imported-file";
    }

    auto extension = filename.extension().string();
    std::stringstream stream;
    stream << stem << "_" << index << extension;
    return stream.str();
}

std::string makeImportID(const STI::Device::DeviceID& deviceID, unsigned long long index)
{
    std::stringstream stream;
    stream << deviceID.getID() << "/import/" << index;
    return stream.str();
}

bool exceedsImportSizeLimit(unsigned fileSize, std::size_t importMaxBytes)
{
    return importMaxBytes > 0 && static_cast<std::size_t>(fileSize) > importMaxBytes;
}

} // namespace

struct LocalPersistenceManager::ImportRegistryState
{
    std::mutex mutex;
    unsigned long long nextImportIndex = 1;
    std::map<std::string, ImportedFileRecord> imports;
};

LocalPersistenceManager::LocalPersistenceManager(const DeviceID& deviceID, const Configuration& config, const std::string& basePath,
        const std::shared_ptr<STI::Utils::FileHolderFactory>& fileHolderFactory,
        const std::shared_ptr<STI::Device::DeviceCollection>& collection,
        const std::shared_ptr<STI::Device::VersionManager>& versionManager)
: localDeviceID(deviceID),
fileHolderFactory(fileHolderFactory),
resultBuffer( config.get<int>("PersistenceManager", "resultBufferSize", 5) ),
sequenceBuffer( config.get<int>("PersistenceManager", "sequenceBufferSize", 5) ),
finalSequences( config.get<int>("PersistenceManager", "sequenceBufferSize", 5) ),
deviceCollection(collection),
versionManager(versionManager),
basePath(basePath),
importMaxBytes(config.get<unsigned>("PersistenceManager", "importMaxBytes", defaultImportMaxBytes))
{
    retention = std::make_shared<STI::Engine::SequenceRetention>(
        config.get<unsigned>("PersistenceManager", "sequenceMaxRuns", 32).get(),
        config.get<uint64_t>("PersistenceManager", "sequenceMaxBytes", 1073741824).get());
    importRegistry = std::make_shared<ImportRegistryState>();

    auto server = std::make_shared<STI::Utils::LocalFileServer>(deviceID);
    setFileServer(server);

    defaultRepository = std::make_shared<SerializedRepository>(basePath);
    transientRepository = std::make_shared<TransientRepository>(basePath, server);

    auto resultsCollectionFactory = std::make_shared<STI::Engine::LocalResultsCollectorFactory>();
    setResultsCollectorFactory(resultsCollectionFactory);

    virtualFileServerFactory = std::make_shared<STI::Utils::LocalVirtualFileServerFactory>();
}

bool LocalPersistenceManager::releaseImportedFileRecord(
    const std::shared_ptr<ImportRegistryState>& registry,
    const std::string& importID)
{
    if (registry == nullptr) {
        return false;
    }

    ImportedFileRecord record;
    {
        std::unique_lock<std::mutex> lock(registry->mutex);
        auto it = registry->imports.find(importID);
        if (it == registry->imports.end()) {
            return true;
        }
        record = it->second;
        registry->imports.erase(it);
    }

    bool success = true;
    if (record.fileServer != nullptr) {
        success &= record.fileServer->deleteFile(record.fileID);
    }

    if (record.deletePhysicalFile && record.holder != nullptr) {
        std::error_code ec;
        fs::remove(record.holder->getFilename(), ec);
        success &= !ec || !fs::exists(record.holder->getFilename());
    }

    return success;
}

LocalPersistenceManager::~LocalPersistenceManager()
{
    closePersistenceTargets();
}

void LocalPersistenceManager::attachEngineScheduler(const std::shared_ptr<STI::Engine::EventEngineScheduler>& scheduler)
{
    eventEngineScheduler = scheduler;   //weak_ptr to avoid circular reference...
}

void LocalPersistenceManager::addPersistenceTarget(const std::shared_ptr<PersistenceTarget>& target)
{
    if (target != 0) {
        auto holder = std::make_shared<PersistenceTargetHolder>(target, getBasePath());
        holder->attachPersistenceCallback();
        persistenceTargetHolders.push_back(holder);
        persistenceTargetsClosed = false;
    }
}

void LocalPersistenceManager::loadPersistenceTargets()
{
    for (auto& holder : persistenceTargetHolders) {
        if (holder != 0) {
            holder->load();
        }
    }
}

void LocalPersistenceManager::closePersistenceTargets()
{
    if (persistenceTargetsClosed) {
        return;
    }

    for (auto& holder : persistenceTargetHolders) {
        if (holder != 0) {
            holder->save();
        }
    }

    persistenceTargetHolders.clear();
    persistenceTargetsClosed = true;
}

std::string LocalPersistenceManager::makeBasePath(const std::string& rootPath, const std::string& deviceID, bool autocreate)
{
    std::filesystem::path root(rootPath);
    if (root.empty()) {
        root = std::filesystem::current_path() / ".sti";
    }
    root = std::filesystem::absolute(root).lexically_normal();

    std::error_code ec;

    if (autocreate && !std::filesystem::exists(root, ec) && !ec) {
        std::filesystem::create_directories(root, ec);
    }

    std::string forbidden = "<>:\"\\|?*";
    auto devicePath = root / STI::Utils::replaceChars(deviceID, forbidden, "_");

    ec.clear();
    if (autocreate && !std::filesystem::exists(devicePath, ec) && !ec) {
        std::filesystem::create_directories(devicePath, ec);
    }

    return devicePath.lexically_normal().string();
}

std::string LocalPersistenceManager::getBasePath() const
{
    //basePath = .sti/address/module/name
    return basePath;
}

std::string LocalPersistenceManager::getTemporaryPath() const
{
    if (transientRepository != 0) {
        auto transient = std::dynamic_pointer_cast<TransientRepository>(transientRepository);
        if (transient != 0) {
            return transient->getTemporaryPath();
        }
    }

    return "";
}

bool LocalPersistenceManager::getLogBasePath(const STI::Utils::TimeStamp& timestamp, std::string& logBasePath)
{
    //for date in timestamp

    std::shared_ptr<STI::Engine::ShotRepository> repo;
    if (!getShotRepository(repo)) return false;

    logBasePath = repo->prepareLogPath(timestamp, false);   //don't make path if it doesn't exist
    return true;
}

bool LocalPersistenceManager::getLogBasePath(const STI::Utils::TimeStamp& timestamp, const DeviceID& deviceID, std::string& logBasePath)
{
    //for date in timestamp
    std::string todaysLogPath;
    if (!getLogBasePath(timestamp, todaysLogPath)) return false;

    logBasePath = makeBasePath(todaysLogPath, deviceID.getID(), false);   //don't make path if it doesn't exist

    return true;
}

bool LocalPersistenceManager::makeLogPath(const STI::Utils::TimeStamp& timestamp, std::string& logPath)
{
    std::shared_ptr<STI::Engine::ShotRepository> repo;
    if (!getShotRepository(repo)) return false;

    // basePath/logs/year/month/day/
    logPath = repo->prepareLogPath(timestamp, true);    //make directory sturcture
    return true;
}

bool LocalPersistenceManager::makeLogPath(const STI::Utils::TimeStamp& timestamp, const DeviceID& deviceID, std::string& logPath)
{
    std::string todaysLogPath;  // basePath/logs/year/month/day/
    if (!makeLogPath(timestamp, todaysLogPath)) return false;

    logPath = makeBasePath(todaysLogPath, deviceID.getID());     // todaysLogPath/device_id
    return true;
}

void LocalPersistenceManager::setFileHolderFactory(const std::shared_ptr<STI::Utils::FileHolderFactory>& factory)
{
    fileHolderFactory = factory;
}

void LocalPersistenceManager::setVirtualFileServerFactory(const std::shared_ptr<STI::Utils::VirtualFileServerFactory>& factory)
{
    virtualFileServerFactory = factory;
}

void LocalPersistenceManager::setResultsCollectorFactory(const std::shared_ptr<STI::Engine::ResultsCollectorFactory>& factory)
{
    resultsCollectorFactory = factory;
}

bool LocalPersistenceManager::getFileServer(std::shared_ptr<STI::Utils::FileServer>& server)
{
    server = fileServer;
    return (server != 0);
}

void LocalPersistenceManager::setFileServer(const std::shared_ptr<STI::Utils::FileServer>& server)
{
    fileServer = server;
}

std::shared_ptr<STI::Utils::VirtualFileServer> LocalPersistenceManager::makeVirtualFileServer()
{
    if (virtualFileServerFactory == 0) {
        std::shared_ptr<STI::Utils::VirtualFileServer> empty = std::make_shared<STI::Utils::VirtualFileServer>();
        return empty;
    }
    return virtualFileServerFactory->makeVirtualFileServer();
}

std::shared_ptr<STI::Device::ImportedFile> LocalPersistenceManager::importFile(
    const STI::Utils::FileID& sourceID,
    const std::shared_ptr<STI::Utils::FileServer>& sourceServer,
    const ImportFileOptions& options)
{
    if (sourceServer == nullptr || fileHolderFactory == nullptr || fileServer == nullptr || importRegistry == nullptr) {
        return nullptr;
    }

    int sourceSize = sourceServer->getFileSize(sourceID);
    if (sourceSize > 0 && exceedsImportSizeLimit(static_cast<unsigned>(sourceSize), importMaxBytes)) {
        return nullptr;
    }

    unsigned long long importIndex = 0;
    std::string importID;
    {
        std::unique_lock<std::mutex> lock(importRegistry->mutex);
        importIndex = importRegistry->nextImportIndex++;
        importID = makeImportID(localDeviceID, importIndex);
    }

    std::shared_ptr<STI::Utils::FileHolder> destination;
    bool registerWithFileServer = false;
    bool deletePhysicalFile = false;

    if (options.storage == ImportStorage::DiskTemporary) {
        auto temporaryPath = getTemporaryPath();
        if (temporaryPath.empty()) {
            return nullptr;
        }

        fs::path importPath = fs::path(temporaryPath) / "imports";
        std::error_code ec;
        fs::create_directories(importPath, ec);
        if (ec) {
            return nullptr;
        }

        fs::path destinationPath = importPath / sourceFilenameHint(sourceID);
        if (options.collision == ImportCollisionPolicy::Unique) {
            destinationPath = STI::Utils::makeUniquePath(destinationPath.string());
        }
        else {
            bool exists = fs::exists(destinationPath, ec);
            if (ec) {
                return nullptr;
            }
            if (exists && options.collision == ImportCollisionPolicy::FailIfExists) {
                return nullptr;
            }
            if (exists && options.collision == ImportCollisionPolicy::Replace) {
                fs::remove(destinationPath, ec);
                if (ec) {
                    return nullptr;
                }
            }
        }

        destination = fileHolderFactory->makeFileHolder(
            destinationPath.parent_path().string(),
            destinationPath.filename().string());
        deletePhysicalFile = true;
    }
    else {
        STI::Utils::FileID targetID;
        targetID.origin = localDeviceID.getID();
        targetID.persistenceLocation = localDeviceID.getID();
        targetID.path = "imports";
        targetID.filename = (options.collision == ImportCollisionPolicy::Unique)
            ? importFilenameForIndex(sourceID, importIndex)
            : sourceFilenameHint(sourceID);

        destination = fileHolderFactory->makeVirtualFileHolder(targetID);
        if (destination == nullptr) {
            return nullptr;
        }

        auto destinationID = destination->getID();
        bool exists = fileServer->findFile(destinationID);
        if (exists && options.collision == ImportCollisionPolicy::FailIfExists) {
            return nullptr;
        }
        if (exists && options.collision == ImportCollisionPolicy::Replace) {
            fileServer->deleteFile(destinationID);
        }
        registerWithFileServer = true;
    }

    if (destination == nullptr) {
        return nullptr;
    }

    auto cleanupDestination = [&]() {
        if (registerWithFileServer) {
            fileServer->deleteFile(destination->getID());
        }
        if (deletePhysicalFile) {
            std::error_code ec;
            fs::remove(destination->getFilename(), ec);
        }
    };

    if (!sourceServer->transferFile(sourceID, destination, STI::Utils::FileTransferType::Binary)) {
        cleanupDestination();
        return nullptr;
    }

    if (exceedsImportSizeLimit(destination->getFileSize(), importMaxBytes)) {
        cleanupDestination();
        return nullptr;
    }

    if (registerWithFileServer && !fileServer->addFile(destination)) {
        cleanupDestination();
        return nullptr;
    }

    ImportedFileRecord record;
    record.fileID = destination->getID();
    record.holder = destination;
    record.fileServer = registerWithFileServer ? fileServer : nullptr;
    record.deletePhysicalFile = deletePhysicalFile;

    {
        std::unique_lock<std::mutex> lock(importRegistry->mutex);
        importRegistry->imports[importID] = record;
    }

    auto registry = importRegistry;
    return std::make_shared<ImportedFile>(
        importID,
        record.fileID,
        [registry](const std::string& id) {
            return LocalPersistenceManager::releaseImportedFileRecord(registry, id);
        });
}

bool LocalPersistenceManager::releaseImportedFile(const std::string& importID)
{
    return releaseImportedFileRecord(importRegistry, importID);
}

std::shared_ptr<STI::Utils::FileHolder> LocalPersistenceManager::makeFileHolder(const std::string& path, const std::string& filename)
{
    if (fileHolderFactory != 0) {
        return fileHolderFactory->makeFileHolder(path, filename);
    }

    std::shared_ptr<STI::Utils::FileHolder> nullFile;
    return nullFile;
}

std::shared_ptr<STI::Utils::FileHolder> LocalPersistenceManager::makeVirtualFileHolder(const STI::Utils::FileID& fileID)
{
    if (fileHolderFactory != 0) {
        return fileHolderFactory->makeVirtualFileHolder(fileID);
    }
    
    std::shared_ptr<STI::Utils::FileHolder> nullFile;
    return nullFile;
}

std::shared_ptr<STI::Utils::FileHolder> LocalPersistenceManager::makeVirtualFileHolder(
    const std::shared_ptr<STI::Utils::VirtualFileHolder>& backingHolder)
{
    if (fileHolderFactory != 0) {
        return fileHolderFactory->makeVirtualFileHolder(backingHolder);
    }

    std::shared_ptr<STI::Utils::FileHolder> nullFile;
    return nullFile;
}


void LocalPersistenceManager::setShotRepository(const std::shared_ptr<STI::Engine::ShotRepository>& repo)
{
    shotRepository = repo;
}

bool LocalPersistenceManager::getShotRepository(std::shared_ptr<STI::Engine::ShotRepository>& repo)
{
    if (shotRepository != 0) {
        repo = shotRepository;        
    }
    else {
        repo = defaultRepository;
    }

    return (repo != 0);
}

ShotResultRecord LocalPersistenceManager::transferResults(const std::shared_ptr<STI::Engine::ResultsCollector>& resultsCollector)
{
    ShotResultRecord record(localDeviceID);

    if (resultsCollector == 0) {
        record.recordStatus = STI::Engine::RecordStatus::Error;
        return record;
    }

    std::shared_ptr<ShotResult> shotResult;
    
    if (!getShotLocal(resultsCollector->getShotID(), shotResult)) {
        //Shot not found. This means the data from the local device is not available, and 
        //there is no record of the list of dependent devices that this device owned for this shot.
        record.recordStatus = STI::Engine::RecordStatus::MissingResults;
        return record;
    }

    return transferResults(resultsCollector, shotResult, true);
}


ShotResultRecord LocalPersistenceManager::transferResults(const std::shared_ptr<ResultsCollector>& resultsCollector, 
                                              const std::shared_ptr<ShotResult>& shotResult, bool transferDependents)
{
    ShotResultRecord record(localDeviceID);
    
    if (resultsCollector == 0 || shotResult == 0) {
        record.recordStatus = STI::Engine::RecordStatus::Error;
        return record;
    }

    bool success = true;

    if (versionManager != 0) {
        std::vector<STI::Device::VersionInfo> versions;
        versionManager->getVersions(versions);
        success &= resultsCollector->addVersionInfo(localDeviceID, versions);
    }

    //Attributes
    for (auto& attribs : shotResult->attributes) {
        
        success &= resultsCollector->addAttributes(attribs.first, attribs.second);
    }

    std::shared_ptr<STI::Utils::FileServer> fs;
    std::shared_ptr<STI::Utils::VirtualFileServer> measurementFileServer;

    //Measurements
    if (shotResult->measurements != 0) {
        for (auto& tuple : *shotResult->measurements) {  //tuple = {DeviceID, MeasurementVector}

            if (tuple.second.size() > 0) {

                if (tuple.second.front() != 0 && tuple.second.front()->getFileServer(measurementFileServer)) {
                    fs = makeMeasurementSourceFileServer(measurementFileServer, fileServer);
                }
                else {
                    fs = fileServer;    //default in case Measurement is missing VirtualFileServer
                }
                success &= resultsCollector->addMeasurements(tuple.first, tuple.second, fs);
            }
        }        
    }

    //Messages
    success &= resultsCollector->addMessages(shotResult->messages);

    if (success) {
        record.recordStatus = STI::Engine::RecordStatus::Complete;
    }
    else {
        record.recordStatus = STI::Engine::RecordStatus::Error;
    }

	std::shared_ptr<STI::Device::Device> device;
    std::shared_ptr<PersistenceManager> persistenceManager;

    for (auto& dependency : shotResult->shotResultRecord.dependencies) {

        ShotResultRecord depRecord(dependency.deviceID);

        if (transferDependents) {

            if (deviceCollection->get(dependency.deviceID, device) && device != 0 
                && device->getPersistenceManager(persistenceManager)) {
                
                depRecord = persistenceManager->transferResults(resultsCollector);

            }
            else {
                depRecord.recordStatus = STI::Engine::RecordStatus::MissingDevice;
            }
        }

        record.dependencies.push_back(depRecord);
    }

    return record;
}

bool LocalPersistenceManager::findShotLocal(const STI::Engine::ShotID& sid)
{
    if (resultBuffer.contains(sid)) {
        return true;
    }

    if (transientRepository->findShotResult(sid)) {
        return true;
    }

    bool success = false;
    std::shared_ptr<STI::Engine::ShotRepository> repo;

    if (getShotRepository(repo)) {
        success = repo->findShotResult(sid);
    }

    if (!success) {
        success = defaultRepository->findShotResult(sid);
    }

    return success;
}

bool LocalPersistenceManager::getShotLocal(const STI::Engine::ShotID& sid, std::shared_ptr<STI::Engine::ShotResult>& result)
{
    std::shared_ptr<FullShotResult> fullResult;
    if (resultBuffer.get(sid, fullResult) && fullResult != 0 ) {
        result = fullResult->shotResult;
        return true;
    }

    if (transientRepository->getShotResult(sid, result)) {
        return true;
    }

    bool success = false;
    std::shared_ptr<STI::Engine::ShotRepository> repo;

    if (getShotRepository(repo)) {
        success = repo->getShotResult(sid, result);
    }

    if (!success) {
        success = defaultRepository->getShotResult(sid, result);
    }

    return success;
}

bool LocalPersistenceManager::findBufferedParseResult(const STI::Engine::ParseID& pid, STI::Engine::ShotID& sid)
{
    std::set<STI::Engine::ShotID> shotIDs;
    resultBuffer.getKeys(shotIDs);
    bool found = false;

    for (auto& shotID : shotIDs) {
        if (shotID.parseID == pid) {
            sid = shotID;
            found = true;
            break;
        }
    }
    return found;
}

bool LocalPersistenceManager::getParseResultLocal(const STI::Engine::ParseID& pid, std::shared_ptr<STI::Engine::ParseResult>& parseResult)
{
    std::shared_ptr<FullShotResult> fullResult;
    STI::Engine::ShotID sid;

    //search in shot buffer (recent shots might be associated with parseResult)
    if (findBufferedParseResult(pid, sid) && resultBuffer.get(sid, fullResult) && fullResult != 0) {
        parseResult = fullResult->parseResult;
        return true;
    }

    if (transientRepository->getParseResult(pid, parseResult)) {
        return true;
    }

    bool success = false;
    std::shared_ptr<STI::Engine::ShotRepository> repo;

    if (getShotRepository(repo)) {
        success = repo->getParseResult(pid, parseResult);
    }

    if (!success) {
        success = defaultRepository->getParseResult(pid, parseResult);
    }

    return success;
}


bool LocalPersistenceManager::findShot(const STI::Engine::ShotID& sid)
{
    std::shared_ptr<PersistenceManager> delegate;
    bool hasDelegate = false;

    if (hasDelegate && delegate != 0) {
        if(delegate->findShot(sid)) {
            return true;
        }
    }

    if (sid.parseID.shotType == ShotType::SequenceEntry && retention->contains(sid)) {
        return true;
    }

    return findShotLocal(sid);
}

bool LocalPersistenceManager::getParseResult(const STI::Engine::ParseID& pid, std::shared_ptr<STI::Engine::ParseResult>& parseResult)
{
    std::shared_ptr<PersistenceManager> delegate;
    bool hasDelegate = false;

    if (hasDelegate && delegate != 0) {
        if(delegate->getParseResult(pid, parseResult)) {
            return true;
        }
    }

    if (auto observe = eventEngineScheduler.lock()) {
        if (observe->getParseResult(pid, parseResult)) {
            return true;
        }
    }

    if (getParseResultLocal(pid, parseResult) && parseResult != 0) {
        return true;
    }

    return false;
}

std::shared_ptr<STI::Engine::SequenceInputs> LocalPersistenceManager::beginSequenceInputs(
    STI::Engine::SequenceResult& result, const std::shared_ptr<PersistenceManager>& owner)
{
    return retention->begin(result, owner);
}

STI::Device::SequenceRetentionUsage LocalPersistenceManager::sequenceRetentionUsage() const
{
    return retention->usage();
}

bool LocalPersistenceManager::getShotResult(const STI::Engine::ShotID& sid, std::shared_ptr<STI::Engine::ShotResult>& result)
{
    std::shared_ptr<PersistenceManager> delegate;
    bool hasDelegate = false;

    if (sid.parseID.shotType == ShotType::SequenceEntry) {
        if (auto saved = retention->find(sid)) {
            result = std::move(saved);
            return true;
        }
    }
    if (hasDelegate && delegate != 0) {
        if(delegate->getShotResult(sid, result)) {
            return true;
        }
    }

    if (auto observe = eventEngineScheduler.lock()) {
        if (observe->getShotResult(sid, result)) {
            return true;
        }
    }

    return getShotLocal(sid, result);
}

bool LocalPersistenceManager::getMeasurements(const STI::Engine::ShotID& sid, std::shared_ptr<STI::Engine::MeasurementMap>& measurements)
{
    std::shared_ptr<STI::Engine::ShotResult> shotResult;
    if (getShotResult(sid, shotResult) && shotResult != 0) {
        measurements = shotResult->measurements;
        return (measurements != 0);
    }
    return false;
}

bool LocalPersistenceManager::addToBuffer(const std::shared_ptr<FullShotResult>& fullShotResult)
{
    if (fullShotResult == 0) return false;
    if (fullShotResult->shotResult == 0) return false;

    std::shared_ptr<FullShotResult> bufferedResult;
    if (resultBuffer.addAndRemove(fullShotResult->shotResult->sid, fullShotResult, bufferedResult)) {
        //The buffer was full. Need to save old bufferedResult to disk;
        return saveShotLocal(bufferedResult->shotResult->sid, bufferedResult, false);
    }

    return resultBuffer.contains(fullShotResult->shotResult->sid);;
}

bool LocalPersistenceManager::addToBuffer(const std::shared_ptr<STI::Engine::SequenceResult>& sequenceResult)
{
    if (sequenceResult == 0) return false;

    std::shared_ptr<STI::Engine::SequenceResult> bufferedResult;
    {
        std::lock_guard lock(sequenceCacheMutex);
        const auto& id = sequenceResult->seqid;
        if (finalSequences.contains(id) || sequenceBuffer.contains(id)) return true;
        if (!sequenceBuffer.addAndRemove(id, sequenceResult, bufferedResult)) {
            return sequenceBuffer.contains(id);
        }
    }
    // Save the evicted entry outside the cache lock.
    return saveSequenceLocal(bufferedResult, false);
}


bool LocalPersistenceManager::saveShot(const STI::Engine::ShotID& sid, 
                                        const std::shared_ptr<FullShotResult>& fullShotResult, bool isOwner)
{
    std::shared_ptr<PersistenceManager> delegate;
    bool hasDelegate = false;

    if (hasDelegate && isOwner && delegate != 0) {
        if(delegate->saveShot(sid, fullShotResult, true)) {     //transfer ownership to delegate
            return true;
        }
        //if failed, save locally
    }

    std::shared_ptr<STI::Engine::SequenceResult> sequenceResult;
    // Only update mutable buffered plans. Re-saving a reader's submission
    // snapshot after eviction would overwrite later incremental updates.
    if (sid.parseID.shotType == ShotType::SequenceEntry &&
        sequenceBuffer.get(sid.parseID.sequenceEntryID.seqID, sequenceResult)) {
        
        if (!updateSequence(sid.parseID.sequenceEntryID, sid, STI::Engine::EngineJobStatus::Completed, isOwner)) {
            saveSequence(sequenceResult, isOwner);
        }
    }

    if (isOwner) {
        
        // if (sid.parseID.shotType == STI::Engine::ParseID::ShotType::SingleUndocumented) {
        //     return addToBuffer(shotResult);
        // }

        return saveShotLocal(sid, fullShotResult, isOwner);
    }

    //not owner; save Images with custom ImageWritter
    ResultsPaths resultsPaths;
    getResultsPaths(sid, resultsPaths);
    resultsPaths.dataPath;

    return addToBuffer(fullShotResult);
}

bool LocalPersistenceManager::saveSequenceParseResult(const STI::Engine::ParseID& pid,
                                                      const std::shared_ptr<STI::Engine::ParseResult>& parseResult,
                                                      const STI::Engine::EngineJobStatus& parseStatus,
                                                      bool isOwner)
{
    if (pid.shotType != ShotType::SequenceEntry) return false;
    if (parseResult == 0) return false;
    if (!isOwner) return false;

    std::shared_ptr<STI::Engine::SequenceResult> sequenceResult;
    if (sequenceBuffer.get(pid.sequenceEntryID.seqID, sequenceResult) && sequenceResult != 0) {
        sequenceResult->status[pid.sequenceEntryID.seqIndex] = parseStatus;
    }

    std::shared_ptr<STI::Engine::ShotRepository> repo;
    if (!getShotRepository(repo)) return false;

    auto resultsPaths = repo->preparePaths(pid);
    transferParseResult(parseResult, resultsPaths.timingPath);

    bool success = repo->saveSequenceParseResult(pid.sequenceEntryID, parseResult, parseStatus);

    if (!success) {
        success = defaultRepository->saveSequenceParseResult(pid.sequenceEntryID, parseResult, parseStatus);
    }

    return success;
}

bool LocalPersistenceManager::updateSequence(const STI::Engine::SequenceEntryID& id, const STI::Engine::ShotID& shotID, 
                                             const STI::Engine::EngineJobStatus& shotStatus, bool isOwner)
{
    std::shared_ptr<PersistenceManager> delegate;
    bool hasDelegate = false;

    if (hasDelegate && isOwner && delegate != 0) {
        if(delegate->updateSequence(id, shotID, shotStatus, true)) {     //transfer ownership to delegate
            return true;
        }
        //if failed, save locally
    }

    return updateSequenceLocal(id, shotID, shotStatus, isOwner);
}

bool LocalPersistenceManager::updateSequenceLocal(const STI::Engine::SequenceEntryID& id, const STI::Engine::ShotID& shotID, 
                                             const STI::Engine::EngineJobStatus& shotStatus, bool isOwner)
{
    std::shared_ptr<STI::Engine::ShotRepository> repo;
    if (!getShotRepository(repo)) return false;

    //this should be called when the shot is saved
    if (isOwner && repo->findSequenceResult(id.seqID)) {
        return repo->updateSequence(id, shotID, shotStatus);
    }

    //update buffered result
    std::shared_ptr<STI::Engine::SequenceResult> bufferedResult;
    if (sequenceBuffer.get(id.seqID, bufferedResult)) {
        bufferedResult->addShotResult(id.seqIndex, shotID, shotStatus);
    }
    return false;
}

bool LocalPersistenceManager::saveSequence(const std::shared_ptr<STI::Engine::SequenceResult>& sequenceResult, bool isOwner)
{
    if (sequenceResult == 0) return false;

    std::shared_ptr<PersistenceManager> delegate;
    bool hasDelegate = false;

    if (hasDelegate && isOwner && delegate != 0) {
        if(delegate->saveSequence(sequenceResult, true)) {     //transfer ownership to delegate
            return true;
        }
        //if failed, save locally
    }
    
    addToBuffer(sequenceResult);

    //would help to have a way to update a sequence;  updateSequence(sequenceID, shotResult)

    if (isOwner) {
        return saveSequenceLocal(sequenceResult, isOwner);
    }

    return true;
}

bool LocalPersistenceManager::saveSequenceLocal(const std::shared_ptr<STI::Engine::SequenceResult>& sequenceResult, bool isOwner)
{
    if (sequenceResult == 0) return false;

    std::shared_ptr<STI::Engine::ShotRepository> repo;
    if (!getShotRepository(repo)) return false;

    // //this should be called when the shot is saved
    // if (repo->findSequenceResult(sequenceResult->seqid)) {
    //     repo->updateSequence();
    // }

    ResultsPaths resultsPaths = repo->preparePaths(sequenceResult->seqid);    //e.g., make directory sturcture

    bool success = repo->saveSequence(sequenceResult->seqid, sequenceResult);

    if (!success) {
        success = defaultRepository->saveSequence(sequenceResult->seqid, sequenceResult);
    }

    return success;
}


bool isPartial(const std::shared_ptr<ShotResult>& shotResult)
{
    return false;
}


bool LocalPersistenceManager::getResultsPaths(const STI::Engine::ShotID& sid, ResultsPaths& resultsPaths)
{
    std::shared_ptr<STI::Engine::ShotRepository> repo;
    if (!getShotRepository(repo)) return false;

    if (sid.parseID.shotType == ShotType::SingleUndocumented) {
        repo = transientRepository;
    }

    //happens on (remote) delegate, where data should be saved.
    resultsPaths = repo->preparePaths(sid);    //e.g., make directory sturcture

    return true;
}

//replace resultsDocumenter with localDocumenter and make it a function argument.
//allow engine to call saveShotLocal with a TransientResultsDocumenter which auto deletes itself
//after going out of scope. Data is copied from this documenter into a MixedValue when read() is called.
bool LocalPersistenceManager::saveShotLocal(const STI::Engine::ShotID& sid, 
                                            const std::shared_ptr<FullShotResult>& fullShotResult, bool isOwner)
{
    if (fullShotResult == 0) return false;

    //bool isShotOwner = sid.parseID.jobSourceID == localDeviceID;

    std::shared_ptr<STI::Engine::ShotRepository> repo;
    if (!getShotRepository(repo)) return false;

    if (sid.parseID.shotType == ShotType::SingleUndocumented) {
        repo = transientRepository;
    }

    //happens on (remote) delegate, where data should be saved.
    ResultsPaths resultsPaths = repo->preparePaths(sid);    //e.g., make directory sturcture
    auto collector = resultsCollectorFactory->createResultsCollector(sid, resultsPaths, fileHolderFactory);
    auto shotStatus = fullShotResult->shotResult != 0 ? fullShotResult->shotResult->status : ShotResultStatus::Unknown;

    auto shotRecord = transferResults(collector, fullShotResult->shotResult, isOwner);   //collector is passed on to all devices in shot
    collector->setRecord(shotRecord);
    if (collector->getResults() != 0) {
        collector->getResults()->status = shotStatus;
        if (fullShotResult->shotResult != 0) {
            collector->getResults()->jobOwner = fullShotResult->shotResult->jobOwner;
            // Recollecting an XML reload cannot recover omitted V3 context.
            collector->getResults()->loadedFromXml = fullShotResult->shotResult->loadedFromXml;
        }
    }

    transferParseResult(fullShotResult->parseResult, resultsPaths.timingPath);

    fullShotResult->shotResult = collector->getResults();

    // addToBuffer(fullShotResult);     //causes infinite recursion with call to saveShotLocal

    std::shared_ptr<ShotResult> pin;
    auto transient = std::dynamic_pointer_cast<TransientRepository>(repo);
    if (transient && isOwner && fullShotResult->shotResult && sid.parseID.shotType == ShotType::SequenceEntry) {
        pin = transient->pinFiles(fullShotResult->shotResult);
    }
    bool success = repo->saveShot(sid, fullShotResult);
    if (!success) {
        repo = defaultRepository;
        success = repo->saveShot(sid, fullShotResult);
        pin.reset();
    }
    if (success && isOwner) retention->record(sid, fullShotResult->shotResult, repo, pin);

    if (isOwner && isPartial(fullShotResult->shotResult)) {
        //add to list of partial shots; need to attempt to transfer this result again later
    }

    return success;
}



void LocalPersistenceManager::transferParseResult(std::shared_ptr<ParseResult> parseResult, const std::string& timingPath)
{
    if (parseResult == 0 || parseResult->stackTraceResult == 0 || parseResult->stackTraceResult->stackTraceData == 0) return;

    auto stackTraceData = parseResult->stackTraceResult->stackTraceData;
    auto& files = stackTraceData->getTimingFiles();

    std::shared_ptr<STI::Utils::FileServer> remoteFileServer;
    if (!stackTraceData->getFileServer(remoteFileServer) || remoteFileServer == 0) {
        return;
    }

    auto commonBase = STI::Utils::FileID::commonBasePath(files);    //deepest common path of files

    for (auto& fileID : files) {
        if (!remoteFileServer->findFile(fileID)) {
            //File already persisted; preserve the original FileID for stable links.
            continue;
        }

        fs::path localPath = timingPath;
        fs::path filePath = fileID.path;
        localPath /= filePath.lexically_relative(commonBase);   //relative directory of this file
        localPath /= fileID.filename;

        auto uniqueFilename = STI::Utils::makeUniquePath(localPath.string());
        fs::path uniquePath = uniqueFilename;

        auto localFileHandle = fileHolderFactory->makeFileHolder(uniquePath.parent_path().string(), uniquePath.filename().string());
        if (localFileHandle == 0) {
            continue;
        }

        if (remoteFileServer->transferFile(fileID, localFileHandle, STI::Utils::FileTransferType::Binary)) {
            stackTraceData->replaceFile(fileID.getFullFilename(), localFileHandle->getID());
        }
    }
}

void LocalPersistenceManager::handleMessage(const std::shared_ptr<STI::Device::EngineSchedulerMessage>& mess)
{
    using STI::Device::EngineSchedulerMessage;

    if (mess == 0) return;

    if (mess->originalSourceID() != localDeviceID) return;


    switch(mess->schedulerMessageType) {
        case EngineSchedulerMessage::SchedulerMessageType::ParseComplete:
            //change shot status in sequenceResult
            break;
        case EngineSchedulerMessage::SchedulerMessageType::PlayComplete:
        
            break;
    }

}

void LocalPersistenceManager::addSequence(const std::shared_ptr<STI::Engine::SequenceResult>& sequenceResult)
{
    std::shared_ptr<PersistenceManager> delegate;
    bool hasDelegate = false;

    if (hasDelegate && delegate != 0) {
        delegate->addSequence(sequenceResult);  //transfer ownership to delegate
        return;
    }
    //if failed, save locally
    
    if (saveSequenceLocal(sequenceResult, true)) {
        addToBuffer(sequenceResult);
    }
}


std::shared_ptr<STI::Engine::SequenceResult> LocalPersistenceManager::cacheFinalSequence(
    const std::shared_ptr<const STI::Engine::SequenceResult>& result)
{
    std::lock_guard lock(sequenceCacheMutex);
    retention->publish(result);
    finalSequences.add(result->seqid, result);
    std::shared_ptr<STI::Engine::SequenceResult> live;
    if (sequenceBuffer.get(result->seqid, live)) {
        sequenceBuffer.remove(result->seqid); // never fall back to stale metadata after eviction
    }
    return live;
}

bool LocalPersistenceManager::getSequenceResult(const STI::Engine::SequenceID& id, std::shared_ptr<STI::Engine::SequenceResult>& sequenceResult)
{
    std::shared_ptr<const STI::Engine::SequenceResult> frozen;
    std::shared_ptr<STI::Engine::SequenceResult> live;
    {
        std::lock_guard lock(sequenceCacheMutex);
        if (!finalSequences.get(id, frozen) && !sequenceBuffer.get(id, live)) {
            frozen = retention->snapshot(id);
            if (!frozen) return false;
        }
    }
    // Replacing the caller's previous result can also run a user destructor.
    sequenceResult = frozen ? frozen->copy() : std::move(live);
    return true;
}

bool LocalPersistenceManager::getSequenceLocal(const STI::Engine::SequenceID& seqid, std::shared_ptr<STI::Engine::SequenceResult>& sequenceResult)
{
    bool success = false;
    std::shared_ptr<STI::Engine::ShotRepository> repo;

    if (getShotRepository(repo)) {
        success = repo->getSequenceResult(seqid, sequenceResult);
    }

    if (!success) {
        success = defaultRepository->getSequenceResult(seqid, sequenceResult);
    }

    return success;
}

void LocalPersistenceManager::addPersistenceDelegate(const DeviceID& id, 
                                                     const std::shared_ptr<PersistenceManager>& manager, unsigned priority)
{
    if (!delegates.add(id, manager)) return;

    //ensure unique priority
    unsigned p = priority;
    while (delegatePriorities.contains(p)) {
        p++;
    }

    delegatePriorities.add(p, id);
}

void LocalPersistenceManager::removePersistenceDelegate(const DeviceID& id)
{
    delegates.remove(id);

    std::set<unsigned> priorities;
    delegatePriorities.getKeys(priorities);

    DeviceID priorityID;

    for (auto& p : priorities) {
        if (delegatePriorities.get(p, priorityID) && priorityID == id) {
            delegatePriorities.remove(p);
        }
    }
}
