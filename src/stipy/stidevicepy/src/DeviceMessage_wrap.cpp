
#include <sti/device/DeviceMessage.h>
#include <sti/device/DeviceID.h>
#include <sti/engine/RawEventGroup.h>

#include "MixedValuePy.h"
#include "SequenceAnalysisPy.h"

#include <memory>
#include <map>

#include <pybind11/pybind11.h>
#include <pybind11/stl.h>
#include <pybind11/cast.h>
namespace py = pybind11;

using STI::Device::DeviceMessageType;
using STI::Device::DeviceMessage;
using STI::Device::RefreshDeviceMessage;
using STI::Device::CollectionUpdateMessage;
using STI::Device::ChannelUpdateMessage;
using STI::Device::AttributeUpdateMessage;
using STI::Device::EngineJobUpdateDeviceMessage;
using STI::Device::EngineSchedulerMessage;
using STI::Device::EngineStateMessage;
using STI::Device::MonitorUpdateMessage;
using STI::Device::MonitorStatusUpdateMessage;
using STI::Device::TaskUpdateMessage;
using STI::Python::MixedValuePy;

void init_DeviceMessage(py::module& m) 
{

    py::enum_<DeviceMessageType>(m, "DeviceMessageType")
        .value("Refresh", DeviceMessageType::Refresh)
        .value("CollectionUpdate", DeviceMessageType::CollectionUpdate)
        .value("ChannelUpdate", DeviceMessageType::ChannelUpdate)
        .value("ChannelsRefresh", DeviceMessageType::ChannelsRefresh)
        .value("AttributeUpdate", DeviceMessageType::AttributeUpdate)
        .value("AttributesRefresh", DeviceMessageType::AttributesRefresh)
        .value("MonitorUpdate", DeviceMessageType::MonitorUpdate)
        .value("MonitorStatusUpdate", DeviceMessageType::MonitorStatusUpdate)
        .value("TaskUpdate", DeviceMessageType::TaskUpdate)
        .value("EngineJobUpdate", DeviceMessageType::EngineJobUpdate)
        .value("EngineScheduler", DeviceMessageType::EngineScheduler)
        .value("EngineParser", DeviceMessageType::EngineParser)
        .value("EngineStatus", DeviceMessageType::EngineStatus)
        .value("AnalysisPreview", DeviceMessageType::AnalysisPreview)
        .value("SequenceAnalysisUpdate", DeviceMessageType::SequenceAnalysisUpdate)
        .value("SequencePostProcessingComplete", DeviceMessageType::SequencePostProcessingComplete)
        .value("Unknown", DeviceMessageType::Unknown)
        ;

    py::class_<DeviceMessage, std::shared_ptr<DeviceMessage>>(m, "DeviceMessage")
        .def("sourceID", &DeviceMessage::sourceID)
        .def("originalSourceID", &DeviceMessage::originalSourceID)
        .def("type", &DeviceMessage::getType)
        .def("getDeviceTrace",
            [](const DeviceMessage& mess) {
                const auto& trace = mess.getDeviceTrace();
                
                std::vector<STI::Device::DeviceID> ids;
                trace.getIDs(ids);
                return ids;
            })
        .def("__repr__",
            [](const DeviceMessage& mess) {
                return "<DeviceMessage | type=" 
                    + DeviceMessage::typeToString(mess.getType()) 
                    + ", source=" + mess.sourceID().getID() + ">";
            })
        ;

    using Update = STI::Device::SequenceAnalysisUpdateMessage;
    py::class_<Update, DeviceMessage, std::shared_ptr<Update>>(m, "SequenceAnalysisUpdateMessage")
        .def_readonly("seqid", &Update::seqid)
        .def_readonly("owner", &Update::owner)
        .def_readonly("requestId", &Update::requestId)
        .def_readonly("targetName", &Update::targetName)
        .def_readonly("finished", &Update::finished)
        .def_readonly("total", &Update::total)
        .def_readonly("run", &Update::run)
        .def_readonly("collection", &Update::collection)
        .def_readonly("analysis", &Update::analysis)
        .def_readonly("errorMessage", &Update::errorMessage)
        .def_property_readonly("results", [](const Update& message) {
            return STI::Python::collectedData(message.results);
        });

    using Preview = STI::Device::AnalysisPreviewMessage;
    py::class_<Preview, DeviceMessage, std::shared_ptr<Preview>>(m, "AnalysisPreviewMessage")
        .def_readonly("state", &Preview::state)
        .def_readonly("key", &Preview::key)
        .def_readonly("shot", &Preview::shot)
        .def_readonly("ordinal", &Preview::ordinal)
        .def_property_readonly("targetDevice", [](const Preview& p) { return p.route.target; })
        .def_property_readonly("diagnostic", [](const Preview& p) { return p.route.diagnostic; })
        .def_property_readonly("incarnation", [](const Preview& p) { return p.route.cursor.incarnation; })
        .def_property_readonly("order", [](const Preview& p) { return p.route.cursor.order; });

    using Final = STI::Device::SequencePostProcessingCompleteMessage;
    using Status = STI::Device::PostProcessingStatus;
    py::enum_<Status>(m, "PostProcessingStatus")
        .value("Success", Status::Success)
        .value("Failed", Status::Failed);
    py::class_<Final, DeviceMessage, std::shared_ptr<Final>>(m, "SequencePostProcessingCompleteMessage")
        .def_readonly("seqid", &Final::seqid)
        .def_readonly("owner", &Final::owner)
        .def_readonly("targetDevice", &Final::targetDevice)
        .def_readonly("targetName", &Final::targetName)
        .def_readonly("requestId", &Final::requestId)
        .def_readonly("key", &Final::key)
        .def_readonly("status", &Final::status)
        .def_readonly("errorMessage", &Final::errorMessage)
        .def_property_readonly("results", [](const Final& message) {
            return STI::Python::collectedData(message.results);
        });

    py::class_<RefreshDeviceMessage, DeviceMessage, std::shared_ptr<RefreshDeviceMessage>>(m, "RefreshDeviceMessage")
        .def(py::init<const STI::Device::DeviceID&>(), py::arg("source"))
        ;
        
    // Add, Remove, Refresh
    py::enum_<CollectionUpdateMessage::CollectionMessageType>(m, "CollectionMessageType")
        .value("Add", CollectionUpdateMessage::CollectionMessageType::Add)
        .value("Remove", CollectionUpdateMessage::CollectionMessageType::Remove)
        .value("Refresh", CollectionUpdateMessage::CollectionMessageType::Refresh)
        ;

    py::class_<CollectionUpdateMessage, DeviceMessage, std::shared_ptr<CollectionUpdateMessage>>(m, "CollectionUpdateMessage")
        // .def(py::init<const STI::Device::DeviceID&>(), py::arg("source"))
        .def_readonly("updateType", &CollectionUpdateMessage::updateType)
        ;

    py::enum_<ChannelUpdateMessage::ChannelUpdateMessageType>(m, "ChannelUpdateMessageType")
        .value("ChannelValue", ChannelUpdateMessage::ChannelUpdateMessageType::ChannelValue)
        .value("ChannelName", ChannelUpdateMessage::ChannelUpdateMessageType::ChannelName)
        ;

    py::class_<ChannelUpdateMessage, DeviceMessage, std::shared_ptr<ChannelUpdateMessage>>(m, "ChannelUpdateMessage")
        .def(py::init<const STI::Device::DeviceID&>(), py::arg("source") )
        .def_readonly("channelUpdateType", &ChannelUpdateMessage::channelUpdateType)
        // .def_readonly("channelValues", &ChannelUpdateMessage::channelValues)
        .def("channelValues",
            [](const ChannelUpdateMessage& mess) {
                py::dict values;
                
                for (auto& tuple : mess.channelValues) {
                    MixedValuePy pyval(tuple.second);
                    // values[py::int_{tuple.first}] = pyval.getValue_py();
                    values[py::int_{tuple.first}] = pyval;
                }
                return values;
            })
        .def("measurementValues",
            [](const ChannelUpdateMessage& mess) {
                py::dict values;
                
                for (auto& tuple : mess.measurementValues) {
                    MixedValuePy pyval(tuple.second);
                    values[py::int_{tuple.first}] = pyval;
                }
                return values;
            })
        .def_readonly("channelNumber", &ChannelUpdateMessage::channelNumber, "Only for ChannelName messages")
        .def_readonly("channelName", &ChannelUpdateMessage::channelName)
        ;

    py::class_<AttributeUpdateMessage, DeviceMessage, std::shared_ptr<AttributeUpdateMessage>>(m, "AttributeUpdateMessage")
        // .def(py::init<const STI::Device::DeviceID&>(), py::arg("source") )
        .def(py::init(
            [](const STI::Device::DeviceID& sourceID) 
                {
                    return new AttributeUpdateMessage(sourceID);
                } ), py::arg("sourceID"))
        .def_readonly("attributes", &AttributeUpdateMessage::attributes)
        ;

    py::class_<MonitorUpdateMessage, DeviceMessage, std::shared_ptr<MonitorUpdateMessage>>(m, "MonitorUpdateMessage")
        // .def(py::init<const STI::Device::DeviceID&>(), py::arg("source") )
        .def(py::init(
            [](const STI::Device::DeviceID& sourceID) 
                {
                    return new MonitorUpdateMessage(sourceID);
                } ), py::arg("sourceID"))
        // .def_readonly("updates", &MonitorUpdateMessage::updates)
        .def("updates",
            [](const MonitorUpdateMessage& mess) {
                py::dict values;
                
                for (auto& tuple : mess.updates) {
                    MixedValuePy pyval(tuple.second);
                    // values[py::int_{tuple.first}] = pyval.getValue_py();
                    values[py::str{tuple.first}] = pyval;
                }
                return values;
            })
        ;

    py::class_<MonitorStatusUpdateMessage, DeviceMessage, std::shared_ptr<MonitorStatusUpdateMessage>>(m, "MonitorStatusUpdateMessage")
        // .def(py::init<const STI::Device::DeviceID&>(), py::arg("source") )
        .def(py::init(
            [](const STI::Device::DeviceID& sourceID) 
                {
                    return new MonitorStatusUpdateMessage(sourceID);
                } ), py::arg("sourceID"))
        // .def_readonly("updates", &MonitorStatusUpdateMessage::updates)
        .def("updates",
            [](const MonitorStatusUpdateMessage& mess) {
                py::dict values;
                
                for (auto& tuple : mess.updates) {
                    // MixedValuePy pyval(tuple.second);
                    // values[py::int_{tuple.first}] = pyval.getValue_py();
                    values[py::str{tuple.first}] = tuple.second;
                }
                return values;
            })
        ;

    py::enum_<TaskUpdateMessage::TaskUpdateType>(m, "TaskUpdateMessageType")
        .value("Status", TaskUpdateMessage::TaskUpdateType::Status)
        .value("Run", TaskUpdateMessage::TaskUpdateType::Run)
        ;

    py::class_<TaskUpdateMessage, DeviceMessage, std::shared_ptr<TaskUpdateMessage>>(m, "TaskUpdateMessage")
        .def_readonly("updateType", &TaskUpdateMessage::updateType)
        .def_readonly("taskID", &TaskUpdateMessage::taskID)
        .def_readonly("taskStatus", &TaskUpdateMessage::taskStatus)
        .def_property_readonly("timestamp",
            [](const TaskUpdateMessage& message) -> py::object {
                if (message.timestamp.has_value()) {
                    return py::cast(message.timestamp.value());
                }
                return py::none();
            })
        ;

    py::class_<EngineJobUpdateDeviceMessage, DeviceMessage, std::shared_ptr<EngineJobUpdateDeviceMessage>>(m, "EngineJobUpdateDeviceMessage")
        .def("targetList", &EngineJobUpdateDeviceMessage::getTargetList)
        // .def("engineJob", &EngineJobUpdateDeviceMessage::getEngineJob)
        .def_readonly("jobID", &EngineJobUpdateDeviceMessage::jobID)
        .def_readonly("jobOwner", &EngineJobUpdateDeviceMessage::jobOwner)
        .def_readonly("jobStatus", &EngineJobUpdateDeviceMessage::jobStatus)
        .def_readonly("engineID", &EngineJobUpdateDeviceMessage::engineID)
        .def_readonly("shotConfig", &EngineJobUpdateDeviceMessage::shotConfig)
        .def_readonly("overwrittenVars", &EngineJobUpdateDeviceMessage::overwrittenVars)
        .def_readonly("parsingMessageCount", &EngineJobUpdateDeviceMessage::parsingMessageCount)
        .def_readonly("playingMessageCount", &EngineJobUpdateDeviceMessage::playingMessageCount)
        ;


    //SchedulerMessageType { ParseComplete, YieldParse, PartialParse, PlayReady, PlayComplete, YieldPlay };
    py::enum_<EngineSchedulerMessage::SchedulerMessageType>(m, "SchedulerMessageType")
        .value("ParseComplete", EngineSchedulerMessage::SchedulerMessageType::ParseComplete)
        .value("YieldParse", EngineSchedulerMessage::SchedulerMessageType::YieldParse)
        .value("PartialParse", EngineSchedulerMessage::SchedulerMessageType::PartialParse)
        .value("PlayReady", EngineSchedulerMessage::SchedulerMessageType::PlayReady)
        .value("PlayComplete", EngineSchedulerMessage::SchedulerMessageType::PlayComplete)
        .value("YieldPlay", EngineSchedulerMessage::SchedulerMessageType::YieldPlay)
        ;

    py::class_<EngineSchedulerMessage, DeviceMessage, std::shared_ptr<EngineSchedulerMessage>>(m, "EngineSchedulerMessage")
        .def_readonly("schedulerMessageType", &EngineSchedulerMessage::schedulerMessageType)
        .def_readonly("jobID", &EngineSchedulerMessage::jobID)
        .def_readonly("handledEvents", &EngineSchedulerMessage::handledEvents)
        .def_readonly("unhandledEvents", &EngineSchedulerMessage::unhandledEvents)
        .def_readonly("upstreamPartnerEvents", &EngineSchedulerMessage::upstreamPartnerEvents)    
        .def_readonly("messages", &EngineSchedulerMessage::messages)
        .def_readonly("engineState", &EngineSchedulerMessage::engineState)
        ;

    py::class_<EngineStateMessage, DeviceMessage, std::shared_ptr<EngineStateMessage>>(m, "EngineStateMessage")
        .def_readonly("engineStates", &EngineStateMessage::engineStates)
        ;

}
