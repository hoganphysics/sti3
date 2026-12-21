#ifndef STI_DEVICE_DEVICEMESSAGE_H
#define STI_DEVICE_DEVICEMESSAGE_H

#include <sti/engine/PostProcessIdentity.h>
#include <sti/device/DeviceID.h>
#include <sti/device/Monitor.h>
#include <sti/fwd/EventEngine_fwd.h>
#include <sti/engine/RawEvent.h>
#include <sti/engine/EngineJobID.h>
#include <sti/device/GroupableMessage.h>
#include <sti/engine/EngineParsingMessage.h>
#include <sti/engine/EngineParsingMessageCount.h>
#include <sti/engine/EnginePlayingMessage.h>
#include <sti/engine/EnginePlayingMessageCount.h>
#include <sti/engine/EngineState.h>
#include <sti/engine/EventEngineJob.h>
#include <sti/engine/EventEngineJobList.h>
#include <sti/device/DeviceMessageType.h>
#include <sti/device/DeviceTrace.h>
#include <sti/engine/EngineID.h>
#include <sti/engine/EngineJobStatus.h>
#include <sti/engine/SequenceJob.h>
#include <sti/engine/ShotConfig.h>
#include <sti/engine/ShotID.h>
#include <sti/utils/MetaData.h>
#include <sti/utils/Task.h>

#include <optional>
#include <sstream>

namespace STI
{
namespace Device
{


// enum class DeviceMessageType { 
// 	Refresh, CollectionUpdate, 
// 	ChannelUpdate, ChannelsRefresh, 
// 	AttributeUpdate, AttributesRefresh, 
// 	MonitorUpdate, MonitorStatusUpdate 
// 	EngineJobUpdate,
// 	EngineScheduler, 
// 	EngineParser,
// 	EngineStatus,
// 	Unknown };
//DeviceMessage, 
//DeviceMessageReceiver::addListener, ::removeListener, ::refreshListenerGroups, ::clearAllListenerGroups, 
//and add a dedicated ListenerGroupMap instance
//Message relayer

class DeviceMessage
{
public:
	DeviceMessage() : _type(DeviceMessageType::Unknown) {}
	DeviceMessage(const STI::Device::DeviceID& source, DeviceMessageType type);
	DeviceMessage(const STI::Device::DeviceTrace& trace, DeviceMessageType type);
//	DeviceMessage(const STI::Device::DeviceID& relayingID, const DeviceMessage& message);
	virtual ~DeviceMessage();

	const STI::Device::DeviceID sourceID() const;

	const STI::Device::DeviceID originalSourceID() const;

	DeviceMessageType getType() const;
	const DeviceTrace& getDeviceTrace() const;

	void addRelayingID(const STI::Device::DeviceID& relayingID);


	template <typename T>
	static bool convert(const std::shared_ptr<DeviceMessage>& evt, std::shared_ptr<T>& outEvt)
	{
		if (evt == 0) {
			return false;
		}

		bool success = false;
		auto rde = std::dynamic_pointer_cast<T>(evt);
		if (rde != 0) {
			outEvt = rde;
			success = true;
		}
		return success;
	}
	
	static DeviceMessageType getMessageClassType() { return DeviceMessageType::Unknown; }

	static std::string typeToString(const DeviceMessageType& type);

private:

	DeviceMessageType _type;
	STI::Device::DeviceTrace _trace;
};


class RefreshDeviceMessage : public DeviceMessage
{
public:

	RefreshDeviceMessage(const STI::Device::DeviceTrace& trace) : DeviceMessage(trace, DeviceMessageType::Refresh) {}

	static DeviceMessageType getMessageClassType() { return DeviceMessageType::Refresh; }

private:

};



class CollectionUpdateMessage;

class CollectionUpdateMessage : public DeviceMessage, 
						  		public STI::Device::GroupableMessage<CollectionUpdateMessage>
{
public:

	enum class CollectionMessageType { Add, Remove, Refresh };

	CollectionUpdateMessage(const STI::Device::DeviceTrace& trace) 
	: DeviceMessage(trace, DeviceMessageType::CollectionUpdate), updateType(CollectionMessageType::Refresh)
	{
	}

	static std::shared_ptr<CollectionUpdateMessage> makeMessage(const STI::Device::DeviceID& source)
	{
		STI::Device::DeviceTrace trace(source);
		auto mess = std::make_shared<CollectionUpdateMessage>(trace);
		return mess;
	}

	// CollectionUpdateMessage(const STI::Device::DeviceID& source, const CollectionMessageType& type, const STI::Device::DeviceID& updatedID) 
	// : DeviceMessage(source, DeviceMessageType::CollectionUpdate), id(id), updateType(type)
	// {
	// 	channelValues[channel] = value;
	// }
	
	static DeviceMessageType getMessageClassType() { return DeviceMessageType::CollectionUpdate; }

    bool appendMessage(const CollectionUpdateMessage& mess)
	{
		return true;
	}
    
	bool groupable() const
	{
		return true;
	}

	CollectionUpdateMessage& get()
	{
		return *this;
	}

	CollectionMessageType updateType;

};



class ChannelUpdateMessage;

class ChannelUpdateMessage : public DeviceMessage, 
							 public STI::Device::GroupableMessage<ChannelUpdateMessage>
{
public:

	enum class ChannelUpdateMessageType { ChannelValue, ChannelName };

	ChannelUpdateMessage(const STI::Device::DeviceTrace& trace) 
	: DeviceMessage(trace, DeviceMessageType::ChannelUpdate) 
	{
		channelUpdateType = ChannelUpdateMessageType::ChannelValue;
	}

	ChannelUpdateMessage(const STI::Device::DeviceTrace& trace, short channel, const STI::Utils::MixedValue& value) 
	: DeviceMessage(trace, DeviceMessageType::ChannelUpdate) 
	{
		channelUpdateType = ChannelUpdateMessageType::ChannelValue;
		channelValues[channel] = value;
	}

	static std::shared_ptr<ChannelUpdateMessage> makeMeasurementMessage(
		const STI::Device::DeviceTrace& trace, short channel, const STI::Utils::MixedValue& value)
	{
		auto message = std::make_shared<ChannelUpdateMessage>(trace);
		message->measurementValues[channel] = value;
		return message;
	}

	ChannelUpdateMessage(const STI::Device::DeviceTrace& trace, short channel, const std::string& name) 
	: DeviceMessage(trace, DeviceMessageType::ChannelUpdate) 
	{
		channelUpdateType = ChannelUpdateMessageType::ChannelName;
		channelNumber = channel;
		channelName = name;
	}
	
	static DeviceMessageType getMessageClassType() { return DeviceMessageType::ChannelUpdate; }

    bool appendMessage(const ChannelUpdateMessage& mess)
	{
        for (auto& pair : mess.channelValues) {
            channelValues[pair.first] = pair.second;  //overwrites
        }
        for (auto& pair : mess.measurementValues) {
            measurementValues[pair.first] = pair.second;  //overwrites
        }
		return true;
	}
    
	bool groupable() const
	{
		return channelUpdateType == ChannelUpdateMessageType::ChannelValue;
	}

	ChannelUpdateMessage& get()
	{
		return *this;
	}

	ChannelUpdateMessageType channelUpdateType;
	std::map<short, STI::Utils::MixedValue> channelValues;	//just {channel, value} pairs
	std::map<short, STI::Utils::MixedValue> measurementValues;	//just {channel, measurement} pairs

	//only used for ChannelName messages
	short channelNumber;
	std::string channelName;

};


class AttributeUpdateMessage;

class AttributeUpdateMessage : public DeviceMessage,
							   public STI::Device::GroupableMessage<AttributeUpdateMessage>
{
public:

	AttributeUpdateMessage(const STI::Device::DeviceTrace& trace) 
	: DeviceMessage(trace, DeviceMessageType::AttributeUpdate) 
	{
	}

	AttributeUpdateMessage(const STI::Device::DeviceTrace& trace, const std::string& key, const std::string& value) 
	: DeviceMessage(trace, DeviceMessageType::AttributeUpdate) 
	{
		attributes[key] = value;
	}

	static DeviceMessageType getMessageClassType() { return DeviceMessageType::AttributeUpdate; }

    bool appendMessage(const AttributeUpdateMessage& mess)
	{
        for (auto& pair : mess.attributes) {
            attributes[pair.first] = pair.second;  //overwrites
        }
		return true;
	}
	
	bool groupable() const
	{
		return true;
	}

    AttributeUpdateMessage& get()
	{
		return *this;
	}

	std::map<std::string, std::string> attributes;	//just {key, value} pairs

	std::string toString() const
	{
		std::stringstream mess;
		mess << "AttributeUpdate {\n";
		
		for (auto& pair : attributes) {
			mess << "\t" << pair.first << " -> " << pair.second << "\n";
		}
		mess << "}";
		return mess.str();
	}
};


class MonitorUpdateMessage;


class MonitorUpdateMessage : public DeviceMessage,
							   public STI::Device::GroupableMessage<MonitorUpdateMessage>
{
public:

	MonitorUpdateMessage(const STI::Device::DeviceTrace& trace) 
	: DeviceMessage(trace, DeviceMessageType::MonitorUpdate) 
	{
	}

	MonitorUpdateMessage(const STI::Device::DeviceTrace& trace, const std::string& id, const STI::Utils::MixedValue& value) 
	: DeviceMessage(trace, DeviceMessageType::MonitorUpdate) 
	{
		updates[id] = value;
	}

	static DeviceMessageType getMessageClassType() { return DeviceMessageType::MonitorUpdate; }

    bool appendMessage(const MonitorUpdateMessage& mess)
	{
        for (auto& pair : mess.updates) {
            updates[pair.first] = pair.second;  //overwrites
        }
		return true;
	}
	
	bool groupable() const
	{
		return true;
	}

    MonitorUpdateMessage& get()
	{
		return *this;
	}

	std::map<std::string, STI::Utils::MixedValue> updates;	//just {key, value} pairs

	std::string toString() const
	{
		std::stringstream mess;
		mess << "MonitorUpdate {\n";
		
		for (auto& pair : updates) {
			mess << "\t" << pair.first << " -> " << pair.second.print() << "\n";
		}
		mess << "}";
		return mess.str();
	}
};


class MonitorStatusUpdateMessage;


class MonitorStatusUpdateMessage : public DeviceMessage,
							   public STI::Device::GroupableMessage<MonitorStatusUpdateMessage>
{
public:

	MonitorStatusUpdateMessage(const STI::Device::DeviceTrace& trace) 
	: DeviceMessage(trace, DeviceMessageType::MonitorStatusUpdate) 
	{
	}

	MonitorStatusUpdateMessage(const STI::Device::DeviceTrace& trace, const std::string& id, const STI::Device::MonitorStatus& status) 
	: DeviceMessage(trace, DeviceMessageType::MonitorStatusUpdate) 
	{
		updates[id] = status;
	}

	static DeviceMessageType getMessageClassType() { return DeviceMessageType::MonitorStatusUpdate; }

    bool appendMessage(const MonitorStatusUpdateMessage& mess)
	{
        for (auto& pair : mess.updates) {
            updates[pair.first] = pair.second;  //overwrites
        }
		return true;
	}
	
	bool groupable() const
	{
		return true;
	}

    MonitorStatusUpdateMessage& get()
	{
		return *this;
	}

	std::map<std::string, STI::Device::MonitorStatus> updates;	//just {key, value} pairs

	std::string toString() const
	{
		const auto statusToString = [](const MonitorStatus& status) {
			switch (status) {
			case MonitorStatus::Active:
				return "Active";
			case MonitorStatus::Inactive:
				return "Inactive";
			case MonitorStatus::Missing:
				return "Missing";
			}

			return "Missing";
		};

		std::stringstream mess;
		mess << "MonitorStatusUpdate {\n";
		
		for (auto& pair : updates) {
			mess << "\t" << pair.first << " -> " << statusToString(pair.second) << "\n";
		}
		mess << "}";
		return mess.str();
	}
};

class TaskUpdateMessage : public DeviceMessage
{
public:

	enum class TaskUpdateType { Status, Run };

	TaskUpdateMessage(const STI::Device::DeviceTrace& trace)
	: DeviceMessage(trace, DeviceMessageType::TaskUpdate),
	  updateType(TaskUpdateType::Status),
	  taskStatus(STI::Utils::TaskStatus::Missing)
	{
	}

	TaskUpdateMessage(const STI::Device::DeviceTrace& trace, const std::string& taskID,
		const STI::Utils::TaskStatus& taskStatus)
	: DeviceMessage(trace, DeviceMessageType::TaskUpdate),
	  updateType(TaskUpdateType::Status),
	  taskID(taskID),
	  taskStatus(taskStatus)
	{
	}

	TaskUpdateMessage(const STI::Device::DeviceTrace& trace, const std::string& taskID,
		const STI::Utils::TimeStamp& timestamp)
	: DeviceMessage(trace, DeviceMessageType::TaskUpdate),
	  updateType(TaskUpdateType::Run),
	  taskID(taskID),
	  taskStatus(STI::Utils::TaskStatus::Missing),
	  timestamp(timestamp)
	{
	}

	static DeviceMessageType getMessageClassType() { return DeviceMessageType::TaskUpdate; }

	TaskUpdateType updateType;
	std::string taskID;
	STI::Utils::TaskStatus taskStatus;
	std::optional<STI::Utils::TimeStamp> timestamp;
};

class EngineJobUpdateDeviceMessage : public DeviceMessage
{
public:

	EngineJobUpdateDeviceMessage(const STI::Device::DeviceTrace& trace) 
	: DeviceMessage(trace, DeviceMessageType::EngineJobUpdate), targetList(STI::Engine::EventEngineJobList::Completed)
	{
	}
	
	EngineJobUpdateDeviceMessage(const STI::Device::DeviceTrace& trace, STI::Engine::EventEngineJobList targetList) 
	: DeviceMessage(trace, DeviceMessageType::EngineJobUpdate), targetList(targetList)
	{
	}

	EngineJobUpdateDeviceMessage(const STI::Device::DeviceTrace& trace, 
		const std::shared_ptr<STI::Engine::EventEngineJob>& job, STI::Engine::EventEngineJobList targetList) 
	: DeviceMessage(trace, DeviceMessageType::EngineJobUpdate)
	{
		switch (targetList) {
			case STI::Engine::EventEngineJobList::Queued:
				toQueuedList(job);
				break;
			case STI::Engine::EventEngineJobList::Running:
				toRunningList(job);
				break;
			case STI::Engine::EventEngineJobList::Completed:
				toCompleteList(job);
				break;
			case STI::Engine::EventEngineJobList::Archived:
				toArchive(job);
				break;
			default:
				toCompleteList(job);
		}
	}

	static DeviceMessageType getMessageClassType() { return DeviceMessageType::EngineJobUpdate; }

	void toQueuedList(const std::shared_ptr<STI::Engine::EventEngineJob>& job)
	{
		targetList = STI::Engine::EventEngineJobList::Queued;
		setJob(job);
	}
	void toRunningList(const std::shared_ptr<STI::Engine::EventEngineJob>& job)
	{
		targetList = STI::Engine::EventEngineJobList::Running;
		setJob(job);
	}
	void toCompleteList(const std::shared_ptr<STI::Engine::EventEngineJob>& job)
	{
		targetList = STI::Engine::EventEngineJobList::Completed;
		setJob(job);
	}
	void toArchive(const std::shared_ptr<STI::Engine::EventEngineJob>& job)
	{
		targetList = STI::Engine::EventEngineJobList::Archived;
		setJob(job);
	}


	STI::Engine::EventEngineJobList getTargetList() const
	{
		return targetList;
	}

	// std::shared_ptr<STI::Engine::EventEngineJob> getEngineJob() const
	// {
	// 	return engineJob;
	// }

	STI::Engine::EngineJobID getJobID() const { return jobID; }
    STI::Device::DeviceID getJobOwner() const { return jobOwner; }
    STI::Engine::EngineJobStatus getStatus() const { return jobStatus; }

	STI::Engine::EngineJobID jobID;
    STI::Device::DeviceID jobOwner;
    STI::Engine::EngineJobStatus jobStatus;

	STI::Engine::EngineID engineID;
	STI::Engine::ShotConfig shotConfig;
	std::set<STI::Engine::ParsedVar> overwrittenVars;

	STI::Engine::EngineParsingMessageCount parsingMessageCount;
	STI::Engine::EnginePlayingMessageCount playingMessageCount;

	static std::string jobTargetToString(STI::Engine::EventEngineJobList target) 
	{
		std::string result;

		switch (target)
		{
		case STI::Engine::EventEngineJobList::Queued:
			result = "Queued";
			break;
		case STI::Engine::EventEngineJobList::Running:
			result = "Running";
			break;
		case STI::Engine::EventEngineJobList::Completed:
			result = "Completed";
			break;
		case STI::Engine::EventEngineJobList::Archived:
			result = "Archived";
			break;			
		default:
			result = "Unknown";
			break;
		}

		return result;
	}


	void toQueuedList(const std::shared_ptr<STI::Engine::SequenceJob>& job)
	{
		targetList = STI::Engine::EventEngineJobList::Queued;
		setSequenceJob(job);
	}
	void toRunningList(const std::shared_ptr<STI::Engine::SequenceJob>& job)
	{
		targetList = STI::Engine::EventEngineJobList::Running;
		setSequenceJob(job);
	}
	void toCompleteList(const std::shared_ptr<STI::Engine::SequenceJob>& job)
	{
		targetList = STI::Engine::EventEngineJobList::Completed;
		setSequenceJob(job);
	}
	void toArchive(const std::shared_ptr<STI::Engine::SequenceJob>& job)
	{
		targetList = STI::Engine::EventEngineJobList::Archived;
		setSequenceJob(job);
	}

private:

	void setJob(const std::shared_ptr<STI::Engine::EventEngineJob>& engineJob);
	void setSequenceJob(const std::shared_ptr<STI::Engine::SequenceJob>& job);

	STI::Engine::EventEngineJobList targetList;	//the list the job belongs in
	// std::shared_ptr<STI::Engine::EventEngineJob> engineJob;

};



//should rename this EngineParserMessage
//EngineSchedulerMessage should deal with requesting parse/play across network
class EngineSchedulerMessage : public DeviceMessage
{
public:

	//enum class ReserveStatus { Success, Yield };
	enum class SchedulerMessageType { ParseComplete, YieldParse, PartialParse, PlayReady, PlayComplete, YieldPlay };

	EngineSchedulerMessage(const STI::Device::DeviceTrace& trace, const SchedulerMessageType& type) 	//STI::Device::DeviceID originalSource,
	: DeviceMessage(trace, DeviceMessageType::EngineScheduler), schedulerMessageType(type)	//, originalSource(originalSource) 
	{
		engineState = STI::Engine::EngineState::Unknown;
	}
	
	static DeviceMessageType getMessageClassType() { return DeviceMessageType::EngineScheduler; }

	SchedulerMessageType schedulerMessageType;

	STI::Engine::EngineJobID jobID;

	std::shared_ptr<STI::Engine::EventEngine> getEngine() const
	{
		return _engine;
	}
	void setEngine(const std::shared_ptr<STI::Engine::EventEngine>& engine)
	{
		_engine = engine;
	}

	std::shared_ptr<STI::Engine::RawEventGroup> handledEvents;	//:device generated events that are being sent upstream for documentation, but they have already been parsed
	std::shared_ptr<STI::Engine::RawEventGroup> unhandledEvents;	//:device generated events that have not been parsed and are being sent upstream so their target can be found. 

	std::shared_ptr<STI::Engine::RawEventGroup> upstreamPartnerEvents;

	std::vector<STI::Engine::EngineParsingMessage> messages;
	std::vector<STI::Engine::EnginePlayingMessage> playMessages;

	STI::Engine::EngineState engineState;

private:

	std::shared_ptr<STI::Engine::EventEngine> _engine;
};


class EngineParserDeviceMessage : public DeviceMessage
{
public:

	EngineParserDeviceMessage(const STI::Device::DeviceTrace& trace, const STI::Engine::ParseID& parseID) 
	: DeviceMessage(trace, DeviceMessageType::EngineParser), pid(parseID)
	{
	}

	static DeviceMessageType getMessageClassType() { return DeviceMessageType::EngineParser; }

	void addParseMessage(const STI::Engine::EngineParsingMessage& message)
	{
		messages.push_back(message);
	}

	//errors, warnings
	//status
	STI::Engine::ParseID pid;
	std::vector<STI::Engine::EngineParsingMessage> messages;

};



class EngineStateMessage;

class EngineStateMessage : public DeviceMessage,
						   public STI::Device::GroupableMessage<EngineStateMessage>
{
public:

	EngineStateMessage(const STI::Device::DeviceTrace& trace)
	: DeviceMessage(trace, DeviceMessageType::EngineStatus)
	{
	}

	EngineStateMessage(const STI::Device::DeviceTrace& trace, const STI::Engine::EngineID& engineID, const STI::Engine::EngineState& state) 
	: DeviceMessage(trace, DeviceMessageType::EngineStatus) 
	{
		engineStates[engineID] = state;
	}

	static DeviceMessageType getMessageClassType() { return DeviceMessageType::EngineStatus; }

    bool appendMessage(const EngineStateMessage& mess)
	{
		for (auto& pair : mess.engineStates) {
			engineStates[pair.first] = pair.second;
		}
		return true;
	}
	
	bool groupable() const
	{
		return true;
	}

    EngineStateMessage& get()
	{
		return *this;
	}

	std::map<STI::Engine::EngineID, STI::Engine::EngineState> engineStates;

};


enum class PostProcessingStatus { Success, Failed };


// Each update is self-contained so observers can join after acquisition.
class SequenceAnalysisUpdateMessage : public DeviceMessage
{
public:
    explicit SequenceAnalysisUpdateMessage(const DeviceTrace& trace)
        : DeviceMessage(trace, getMessageClassType()) {}

    static DeviceMessageType getMessageClassType() { return DeviceMessageType::SequenceAnalysisUpdate; }

    STI::Engine::SequenceID seqid;
    DeviceID owner;
    std::string requestId;
    std::string targetName;
    std::size_t finished = 0;
    std::optional<std::size_t> total;
    std::string run = "acquiring";
    std::string collection = "off";
    std::string analysis = "pending";
    STI::Utils::MetaData results;
    std::string errorMessage;
};

// One authoritative preview for each observation. The legacy feeds stay separate.
class AnalysisPreviewMessage : public DeviceMessage
{
public:
    explicit AnalysisPreviewMessage(const DeviceTrace& trace)
        : DeviceMessage(trace, getMessageClassType()), state(trace) {}
    static DeviceMessageType getMessageClassType() { return DeviceMessageType::AnalysisPreview; }

    SequenceAnalysisUpdateMessage state;
    Engine::AnalysisRoute route;
    std::optional<std::string> key;
    std::optional<Engine::ShotID> shot;
    std::uint32_t ordinal = 0;
};

class SequencePostProcessingCompleteMessage : public DeviceMessage
{
public:
    explicit SequencePostProcessingCompleteMessage(const DeviceTrace& trace)
        : DeviceMessage(trace, getMessageClassType()) {}

    static DeviceMessageType getMessageClassType() { return DeviceMessageType::SequencePostProcessingComplete; }

    STI::Engine::SequenceID seqid;
    DeviceID owner;
    DeviceID targetDevice;
    std::string targetName;
    std::string requestId;
    std::optional<std::string> key;
    PostProcessingStatus status = PostProcessingStatus::Failed;
    STI::Utils::MetaData results;
    std::string errorMessage;
};

//Broadcast (pub-sub) when a post-processing target finishes running. Interested
//devices subscribe via addFilter<PostProcessingCompleteMessage> and import the
//results. See docs/notes/postProcess.md, decision 3.
class PostProcessingCompleteMessage : public DeviceMessage
{
public:

	PostProcessingCompleteMessage(const STI::Device::DeviceTrace& trace)
	: DeviceMessage(trace, DeviceMessageType::PostProcessingComplete), status(PostProcessingStatus::Success)
	{
	}

	static DeviceMessageType getMessageClassType() { return DeviceMessageType::PostProcessingComplete; }

	STI::Engine::ShotID shotID;
	std::string targetName;
	STI::Engine::PostProcessIdentity identity;
	STI::Utils::MetaData options;
	PostProcessingStatus status;
	STI::Utils::MetaData results;     //empty when status == Failed
	std::string errorMessage;         //empty when status == Success

};

} //Device
} //STI


#endif
