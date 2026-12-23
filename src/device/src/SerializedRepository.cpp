#include "SerializedRepository.h"
#include "PartnerShotContext.h"

#include <sti/engine/FullShotResult.h>
#include <sti/engine/Measurement.h>
#include <sti/engine/ParseResult.h>
#include <sti/engine/RawEvent.h>
#include <sti/engine/ShotID.h>
#include <sti/engine/ShotResult.h>
#include <sti/engine/SequenceID.h>
#include <sti/engine/SequenceResult.h>

#include "LocalResultsCollector.h"

#include <atomic>
#include <optional>
#include <sstream>
#include <filesystem>
#include <fstream>
#include <system_error>

#include "CerealArchives.h"
#include <cereal/types/map.hpp>
#include <cereal/types/string.hpp>
#include <cereal/types/memory.hpp>
#include <cereal/types/vector.hpp>

using STI::Engine::SerializedRepository;
using STI::Engine::ResultsPaths;
using STI::Engine::ShotID;
using STI::Engine::LocalResultsCollector;
using STI::Engine::SequenceID;
using STI::Engine::SequenceResult;
using STI::Utils::TimeStamp;


SerializedRepository::SerializedRepository(const std::string& baseDevicePath)
: cachedPaths(5), baseDevicePath(baseDevicePath)
{
}

std::string SerializedRepository::makeParseFilename(const ParseID& pid)
{
    return "parse_" + pid.parseTimestamp.time_hh_mm_ss_mmmuuunnn() + ".xml";
}

std::string SerializedRepository::makeShotFilename(const ShotID& sid)
{
    return "shot_" + sid.submissionTime.time_hh_mm_ss_mmmuuunnn() + ".xml";
}

std::string SerializedRepository::makeSequenceFilename(const SequenceID& seqid)
{
    return "seq_" + seqid.timestamp.time_hh_mm_ss_mmmuuunnn() + ".xml";
}


bool SerializedRepository::findParseResult(const ParseID& pid)
{
    auto paths = makePaths(pid.parseTimestamp);

    std::filesystem::path parsePath = paths.experimentPath;
    parsePath /= makeParseFilename(pid);

    return std::filesystem::exists(parsePath);
}

bool SerializedRepository::findShotResult(const ShotID& sid)
{
    auto paths = makePaths(sid.submissionTime);

    std::filesystem::path shotPath = paths.experimentPath;
    shotPath /= makeShotFilename(sid);

    return std::filesystem::exists(shotPath);
}

bool SerializedRepository::findSequenceResult(const SequenceID& seqid)
{
    auto paths = makePaths(seqid.timestamp);

    std::filesystem::path seqPath = paths.sequencePath;
    seqPath /= makeSequenceFilename(seqid);

    return std::filesystem::exists(seqPath);
}

bool SerializedRepository::getMeasurements(const ShotID& sid, std::shared_ptr<MeasurementMap>& measurements)
{
    std::shared_ptr<ShotResult> shotResult;
    
    if (getShotResult(sid, shotResult) && shotResult != 0 && shotResult->measurements != 0) {
        measurements = shotResult->measurements;
        return (measurements != 0);
    }

    return false;
}

ResultsPaths SerializedRepository::preparePaths(const ShotID& sid)
{
    return preparePaths(sid.submissionTime);
}

ResultsPaths SerializedRepository::preparePaths(const ParseID& pid)
{
    return preparePaths(pid.parseTimestamp);
}

ResultsPaths SerializedRepository::preparePaths(const SequenceID& seqid)
{
    ResultsPaths paths = makePaths(seqid.timestamp);

    makePathIfNew(paths.sequencePath);

    return paths;
}

std::string SerializedRepository::prepareLogPath(const STI::Utils::TimeStamp& timeStamp, bool autocreate)
{
    auto logPath = getLogBasePath(timeStamp);

    if(autocreate) {
        makePathIfNew(logPath);
    }

    return logPath;
}


ResultsPaths SerializedRepository::preparePaths(const TimeStamp& timeStamp)
{
    ResultsPaths paths = makePaths(timeStamp);

    makePathIfNew(paths.basePath);
    makePathIfNew(paths.tempPath);
    makePathIfNew(paths.dataPath);
    makePathIfNew(paths.timingPath);
    makePathIfNew(paths.parsePath);
    makePathIfNew(paths.experimentPath);

    return paths;
}

void SerializedRepository::makePathIfNew(const std::string& pathName)
{
    std::filesystem::path newPath = pathName;
    if (newPath.empty()) {
        return;
    }

    std::error_code ec;
    bool pathExists = std::filesystem::exists(newPath, ec);
    if (ec) {
        return;
    }

    if (!pathExists) {
        std::filesystem::create_directories(newPath, ec);
    }
}


namespace {
// Reserve a private sibling directory even for recursive saves of the same
// timestamp. Only closed, successfully written files reach the archive.
struct StagedXml {
    std::filesystem::path directory;
    std::filesystem::path file;

    bool write(const std::filesystem::path& destination, const auto& result)
    {
        static std::atomic<unsigned long long> next{0};
        std::error_code ec;
        for (;;) {
            auto candidate = destination.parent_path() / (".pending-" + std::to_string(next++));
            if (std::filesystem::create_directory(candidate, ec)) {
                directory = std::move(candidate);
                break;
            }
            if (ec) return false;
        }

        file = directory / "archive.tmp";
        std::ofstream stream(file);
        if (!stream) return false;
        {
            cereal::XMLOutputArchive archive(stream);
            archive(result);
        }
        stream.close();
        return stream.good();
    }

    ~StagedXml()
    {
        std::error_code ec;
        if (!file.empty()) std::filesystem::remove(file, ec);
        if (!directory.empty()) std::filesystem::remove(directory, ec);
    }
};
}

bool SerializedRepository::saveShot(const STI::Engine::ShotID& sid, const std::shared_ptr<FullShotResult>& fullShotResult)
{
    if (fullShotResult == 0) return false;

    auto parsePaths = preparePaths(sid.parseID.parseTimestamp);
    auto paths = preparePaths(sid);

    std::filesystem::path serializeParsePath = parsePaths.experimentPath;
    std::filesystem::path serializeShotPath = paths.experimentPath;

    serializeParsePath /= makeParseFilename(sid.parseID);
    serializeShotPath /= makeShotFilename(sid);

    std::error_code ec;
    if (!std::filesystem::exists(serializeParsePath, ec)) {
        StagedXml parse;
        if (ec || !parse.write(serializeParsePath, fullShotResult->parseResult)) return false;
        // Concurrent first saves can share a parse. Preserve the first one.
        std::lock_guard lock(pathMutex);
        if (!std::filesystem::exists(serializeParsePath, ec) && !ec)
            std::filesystem::rename(parse.file, serializeParsePath, ec);
        if (ec) return false;
    }

    // Image serialization may call a FileHolder that reads this repository.
    const auto shot = fullShotResult->shotResult;
    StagedXml staged;
    if (!staged.write(serializeShotPath, shot)) return false;

    std::string text;
    const bool verified = sid.parseID.shotType == ShotType::SequenceEntry &&
        shot && !shot->loadedFromXml && detail::partnerShotContext(*shot, &text);

    auto& shots = archiveFor(sid);
    std::lock_guard lock(shots.mutex);
    std::filesystem::rename(staged.file, serializeShotPath, ec);
    if (ec) return false;

    // A failed replacement leaves the old pair intact. Every successful
    // replacement invalidates the old proof, even on coarse timestamp filesystems.
    shots.contexts.erase(sid.submissionTime);
    if (verified) {
        auto modified = std::filesystem::last_write_time(serializeShotPath, ec);
        if (!ec) {
            shots.contexts.emplace(sid.submissionTime, ShotArchive::Context{modified, std::move(text)});
            if (shots.contexts.size() > 256) shots.contexts.erase(shots.contexts.begin());
        }
    }

    return true;
}

bool SerializedRepository::saveSequenceParseResult(const SequenceEntryID& id, const std::shared_ptr<ParseResult>& parseResult, const EngineJobStatus& parseStatus)
{
    if (parseResult == 0) return false;

    auto paths = preparePaths(parseResult->pid);

    std::filesystem::path serializeParsePath = paths.parsePath;
    serializeParsePath /= makeParseFilename(parseResult->pid);

    if (!std::filesystem::exists(serializeParsePath)) {
        std::ofstream file( serializeParsePath.string() );
        cereal::XMLOutputArchive archive( file );

        archive( parseResult );
    }

    return true;
}

bool SerializedRepository::updateSequence(const SequenceEntryID& id, const ShotID& shotID, const EngineJobStatus& shotStatus)
{
    if (!findSequenceResult(id.seqID)) return false;

    // auto paths = preparePaths(id.seqID);

    //write to streaming xml

    return true;
}

bool SerializedRepository::saveSequence(const SequenceID& seqid, const std::shared_ptr<SequenceResult>& sequenceResult)
{
    if (sequenceResult == 0) return false;

    auto paths = preparePaths(seqid);

    std::filesystem::path serializePath = paths.sequencePath;
    serializePath /= makeSequenceFilename(seqid);
    {
        std::ofstream file( serializePath.string() );
        cereal::XMLOutputArchive archive( file );

        archive( sequenceResult );
    }

    return true;
}


bool SerializedRepository::getParseResult(const ParseID& id, std::shared_ptr<ParseResult>& parseResult)
{
    if (!findParseResult(id)) return false;

    auto paths = preparePaths(id.parseTimestamp);

    std::filesystem::path serializePath = paths.experimentPath;
    serializePath /= makeParseFilename(id);
    {
        std::ifstream file( serializePath.string() );
        if (!file.good() || file.peek() == std::ifstream::traits_type::eof()) {
            // file exists but is empty
            return false;
        }

        try {
            cereal::XMLInputArchive archive( file );  
        
            auto loadedResult = std::make_shared<STI::Engine::ParseResult>();
            archive(loadedResult);
            parseResult = loadedResult;
        }
        catch (const cereal::Exception &e) {
            //failed to load - likely due to version mismatch or corruption
            parseResult.reset();
            return false;
        }
    }

    return true;
}


bool SerializedRepository::getShotResult(const ShotID& sid, std::shared_ptr<ShotResult>& shotResult)
{
    auto paths = makePaths(sid.submissionTime);
    auto path = std::filesystem::path(paths.experimentPath) / makeShotFilename(sid);
    std::stringstream xml;
    std::optional<std::string> expected;
    {
        // Snapshot the bytes and their proof together. Close before allowing
        // replacement on platforms that cannot rename an open file.
        auto& shots = archiveFor(sid);
        std::lock_guard lock(shots.mutex);
        std::ifstream file(path);
        if (!file || !(xml << file.rdbuf())) return false;

        auto saved = shots.contexts.find(sid.submissionTime);
        if (saved != shots.contexts.end()) {
            std::error_code ec;
            auto modified = std::filesystem::last_write_time(path, ec);
            if (!ec && modified == saved->second.modified) expected = saved->second.text;
        }
    }

    // Both decoding and releasing the caller's previous result can reenter.
    try {
        cereal::XMLInputArchive archive(xml);
        auto loaded = std::make_shared<ShotResult>();
        archive(loaded);
        if (loaded && expected) {
            std::string text;
            loaded->verifiedXmlContext = detail::partnerShotContext(*loaded, &text) && text == *expected;
        }
        shotResult = std::move(loaded);
    }
    catch (const cereal::Exception&) {
        shotResult.reset();
        return false;
    }

    return true;
}


bool SerializedRepository::getSequenceResult(const SequenceID& id, std::shared_ptr<SequenceResult>& sequenceResult)
{
    if (!findSequenceResult(id)) return false;

    auto paths = preparePaths(id);

    std::filesystem::path serializePath = paths.sequencePath;
    serializePath /= makeSequenceFilename(id);
    {
        std::ifstream file( serializePath.string() );
        if (!file.good() || file.peek() == std::ifstream::traits_type::eof()) {
            // file exists but is empty
            return false;
        }

        try {
            cereal::XMLInputArchive archive( file );  
        
            auto seq = std::make_shared<STI::Engine::Sequence>();
            auto loadedResult = std::make_shared<STI::Engine::SequenceResult>(id, seq);
            archive(loadedResult);
            sequenceResult = loadedResult;
        }
        catch (const cereal::Exception &e) {
            //failed to load - likely due to version mismatch or corruption
            sequenceResult.reset();
            return false;
        }
    }

    return true;
}

ResultsPaths SerializedRepository::makePaths(const TimeStamp& timeStamp)
{
    std::unique_lock<std::mutex> pathLock(pathMutex);

    ResultsPaths paths;

    if (cachedPaths.get(timeStamp, paths)) {
        return paths;
    }

    std::filesystem::path uniqueBasePath = getShotBasePath(timeStamp);

    paths.basePath = uniqueBasePath.string();

    auto time = timeStamp.time_hh_mm_ss_mmmuuunnn();       //shots stored by timestamp

    auto tempPath = uniqueBasePath / "temp" / time;
    paths.tempPath = tempPath.string();

    auto dataPath = uniqueBasePath / "data" / time;
    paths.dataPath = dataPath.string();

    auto timingPath = uniqueBasePath / "timing" / time;
    paths.timingPath = timingPath.string();

    auto parsePath = uniqueBasePath / "experiments" / time;
    paths.parsePath = parsePath.string();

    auto experimentPath = uniqueBasePath / "experiments" / time;
    paths.experimentPath = experimentPath.string();

    auto sequencePath = uniqueBasePath / "sequences" / time;
    paths.sequencePath = sequencePath.string();

    cachedPaths.add(timeStamp, paths);

    return paths;
}


std::string SerializedRepository::getShotBasePath(const TimeStamp& timeStamp)
{

    std::filesystem::path basePath(baseDevicePath);
    basePath /= "shot_cache";
    basePath /= timeStamp.date_YYYY_MM_DD();
    // basePath /= sid.submissionTime.time_hh_mm_ss_mmmuuunnn();       //shots stored by timestamp
    //auto uniqueBasePath = basePath / sid.playTime.time_hh_mm_ss_mmmuuunnn();

    return basePath.string();
}

std::string SerializedRepository::getLogBasePath(const TimeStamp& timeStamp)
{
    std::filesystem::path basePath(baseDevicePath);
    basePath /= "logs";
    basePath /= timeStamp.date_YYYY_MM_DD("/");

    return basePath.string();
}
