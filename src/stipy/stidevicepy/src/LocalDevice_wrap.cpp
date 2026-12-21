#include "LocalPostProcessingManager.h"
#include <sti/engine/Measurement.h>
#include "SequenceAnalysisPy.h"
#include <sti/engine/SequenceResult.h>
#include <sti/LocalDevice.h>
#include <sti/device/PostProcessingControl.h>

#include <sti/device/DeviceMessageDispatcher.h>
#include <sti/device/LocalAttribute.h>
#include <sti/device/VersionInfo.h>
#include <sti/engine/EngineID.h>
#include <sti/engine/EventEngineScheduler.h>
#include <sti/engine/ShotResult.h>
#include <sti/utils/Image.h>

#include "AttributeManagerPy.h"
#include "ChannelManagerPy.h"
#include "DevicePy.h"
#include "LocalDevicePy.h"
#include <sti/utils/MixedValue.h>
#include "PersistenceManagerPy.h"
#include "SynchronousEventPy.h"
#include "TaskPy.h"

#include <memory>

#include <pybind11/pybind11.h>
#include <pybind11/functional.h>
#include <pybind11/stl.h>
#include <pybind11/cast.h>
#include <pybind11/stl_bind.h>
namespace py = pybind11;

using STI::Python::DevicePy;
using STI::Python::LocalDevicePy;
using STI::Python::LocalDevicePyTrampoline;
using STI::Utils::MixedValueType;
using STI::Device::ChannelType;
using STI::Python::TaskPy;
using STI::Utils::Task;


namespace
{
// A successful final result must preserve every element, including empty lists.
STI::Utils::MixedValue sequenceResultValue(py::handle item, const std::string& path, unsigned depth = 0)
{
    if (item.is_none()) return {};
    if (py::isinstance<py::bool_>(item)) return item.cast<bool>();
    if (py::isinstance<py::int_>(item)) {
        try {
            return item.cast<int>();
        }
        catch (const py::cast_error&) {
            throw std::invalid_argument("Sequence result " + path + " exceeds the signed 32-bit integer range");
        }
    }
    if (py::isinstance<py::float_>(item)) return item.cast<double>();
    if (py::isinstance<py::str>(item)) return item.cast<std::string>();
    if (py::isinstance<py::list>(item) || py::isinstance<py::tuple>(item)) {
        if (depth >= 64) throw std::invalid_argument("Sequence result " + path + " nested too deeply");
        STI::Utils::MixedValue result;
        result.setValue(STI::Utils::MixedValueVector{});
        std::size_t index = 0;
        for (auto element : item) {
            result.addValue(sequenceResultValue(element, path + "[" + std::to_string(index++) + "]", depth + 1));
        }
        return result;
    }
    throw std::invalid_argument("Unsupported sequence result value at " + path);
}

// A stream may call back into a partner. Only copy resident data here.
py::bytes localBytes(const std::shared_ptr<STI::Utils::BinaryData>& data)
{
    char* bytes = nullptr;
    if (!data || !data->hasLocalData() || !data->getBytes(bytes))
        throw std::invalid_argument("Isolated analysis requires resident binary data");
    return py::bytes(bytes, data->bytes());
}

py::object isolatedValue(const STI::Utils::MixedValue& value)
{
    switch (value.getType()) {
    case MixedValueType::Vector: {
        py::list items;
        for (const auto& item : value.getVector()) items.append(isolatedValue(item));
        return items;
    }
    case MixedValueType::Binary:
        return localBytes(value.getBinary());
    case MixedValueType::Image: {
        auto image = value.getImage();
        std::shared_ptr<STI::Utils::BinaryData> pixels;
        if (!image || !image->getData(pixels))
            throw std::invalid_argument("Isolated analysis requires resident image pixels");
        return py::dict(py::arg("width") = image->getWidth(), py::arg("height") = image->getHeight(),
                        py::arg("pixels") = localBytes(pixels));
    }
    case MixedValueType::File:
        throw std::invalid_argument("Isolated analysis cannot transfer file handles");
    default:
        return STI::Python::collectedValue(value);
    }
}

py::dict isolatedShot(const STI::Engine::ShotResult& shot)
{
    py::list values;
    if (shot.measurements) {
        for (const auto& [device, measurements] : *shot.measurements) {
            for (const auto& m : measurements) {
                if (!m || !m->dataReady()) throw std::invalid_argument("Missing measurement");
                values.append(py::dict(py::arg("device") = device.getID(), py::arg("channel") = m->channel(),
                                       py::arg("time") = m->time(), py::arg("data") = isolatedValue(m->data())));
            }
        }
    }
    return py::dict(py::arg("sid") = shot.sid.print(), py::arg("measurements") = values);
}

std::shared_ptr<STI::Device::PostProcessingControl> processing(LocalDevicePy& local)
{
    std::shared_ptr<STI::Device::PostProcessingManager> manager;
    if (auto device = local.getDevice()) device->getPostProcessingManager(manager);
    auto control = std::dynamic_pointer_cast<STI::Device::PostProcessingControl>(manager);
    if (!control) throw std::runtime_error("Local post-processing unavailable");
    return control;
}
}

void init_LocalDevice(py::module& m)
{
    using Pending = STI::Device::PendingCollection;
    py::class_<Pending>(m, "PendingCollection")
        .def_readonly("seqid", &Pending::seqid)
        .def_readonly("requestId", &Pending::requestId)
        .def_readonly("pending", &Pending::pending);
    using Run = STI::Device::PostProcessingRun;
    py::class_<Run>(m, "PostProcessingRun")
        .def_readonly("phase", &Run::phase)
        .def_readonly("run", &Run::run)
        .def_readonly("elapsedMs", &Run::elapsedMs)
        .def_readonly("stalled", &Run::stalled)
        .def_readonly("cancellationRequested", &Run::cancellationRequested);
    using State = STI::Device::PostProcessingState;
    py::class_<State, Run>(m, "PostProcessingState")
        .def_readonly("capacity", &State::capacity)
        .def_readonly("fetchTimeoutMs", &State::fetchTimeoutMs)
        .def_readonly("fitTimeoutMs", &State::fitTimeoutMs)
        .def_readonly("queueDepth", &State::queueDepth)
        .def_readonly("outstandingRoutes", &State::outstandingRoutes)
        .def_readonly("records", &State::records)
        .def_readonly("workers", &State::workers)
        .def_readonly("activeRuns", &State::activeRuns)
        .def_readonly("stopped", &State::stopped);


    py::class_<LocalDevicePy, DevicePy, LocalDevicePyTrampoline, std::shared_ptr<LocalDevicePy>>(m, "LocalDevice") 
        .def(py::init<const std::map<std::string, std::string>&>(), py::arg("config") )
        .def(py::init<const STI::Utils::Configuration&>(), py::arg("config") )
        .def(py::init<const STI::Utils::Configuration&, const std::string&>(), py::arg("config"), py::arg("section") )
        .def(py::init<const std::string&, const std::string&, unsigned short, const std::string&>(), 
                     py::arg("name"), py::arg("address"), py::arg("module"), py::arg("targetServerID") )
        .def(py::init<const std::string&, const std::string&, unsigned short, const std::string&, const STI::Utils::Configuration&>(), 
                     py::arg("name"), py::arg("address"), py::arg("module"), py::arg("targetServerID"), py::arg("config") )

        .def("writeChannel", &LocalDevicePy::writeChannel, py::arg("channelNumber"), py::arg("value"))
        .def("readChannel", &LocalDevicePy::readChannel, py::arg("channelNumber"), py::arg("value"))
        // .def("parseEvents", &LocalDevicePy::parseEvents, py::arg("eventsIn"), py::arg("synchedEvents")) //py::call_guard<py::gil_scoped_release>() , py::keep_alive<1, 2>() py::return_value_policy::reference
        .def("parseEventsWrapper", &LocalDevicePy::parseEventsWrapper, py::arg("eventsIn"), py::arg("synchedEvents"))
        .def("parseEventsDefault", &LocalDevicePy::parseEventsDefault, py::arg("eventsIn"), py::arg("synchedEvents"))
        .def("addInfo", &LocalDevicePy::addInfo, py::arg("id"), py::arg("name"))
        .def("addWarning", &LocalDevicePy::addWarning, py::arg("id"), py::arg("name"))
        .def("throwConflictException", 
            py::overload_cast<const STI::Engine::RawEvent&, const std::string&>(&LocalDevicePy::throwConflictException), 
            py::arg("evt"), py::arg("message"))
        .def("throwConflictException", 
            py::overload_cast<const STI::Engine::RawEvent&, const STI::Engine::RawEvent&, const std::string&>(&LocalDevicePy::throwConflictException), 
            py::arg("event1"), py::arg("event2"), py::arg("message"))
        
        .def("throwParsingException", 
            py::overload_cast<const STI::Engine::RawEvent&, const std::string&>(&LocalDevicePy::throwParsingException), 
            py::arg("evt"), py::arg("message"))
        .def("throwPythonException", &LocalDevicePy::throwPythonException, py::arg("message"))
        .def("addChannel", 
            py::overload_cast<unsigned short, ChannelType, MixedValueType, MixedValueType, const std::string&>(&LocalDevicePy::addChannel), 
            py::arg("channelNumber"), py::arg("type"), py::arg("inputType"), py::arg("outputType"), py::arg("defaultName"))
        .def("addInputChannel", 
            py::overload_cast<unsigned short, STI::Utils::MixedValueType, const std::string&>(&LocalDevicePy::addInputChannel), 
            py::arg("channelNumber"), py::arg("inputType"), py::arg("defaultName"))
        .def("addInputChannel", 
            py::overload_cast<unsigned short, STI::Utils::MixedValueType, STI::Utils::MixedValueType, const std::string&>(&LocalDevicePy::addInputChannel), 
            py::arg("channelNumber"), py::arg("inputType"), py::arg("outputType"), py::arg("defaultName"))
        .def("addOutputChannel", 
            py::overload_cast<unsigned short, STI::Utils::MixedValueType, const std::string&>(&LocalDevicePy::addOutputChannel), 
            py::arg("channelNumber"), py::arg("outputType"), py::arg("defaultName"))

        .def("addPartner", py::overload_cast<const STI::Device::DeviceID&>(&LocalDevicePy::addPartner), 
                py::arg("deviceID"))
        .def("addPartner", py::overload_cast<const STI::Device::DeviceID&, const std::string&>(&LocalDevicePy::addPartner), 
                py::arg("deviceID"), py::arg("alias"))
        .def("addEventTarget", py::overload_cast<const STI::Device::DeviceID&>(&LocalDevicePy::addEventTarget), 
                py::arg("deviceID"))
        .def("addEventTarget", py::overload_cast<const STI::Device::DeviceID&, const std::string&>(&LocalDevicePy::addEventTarget), 
                py::arg("deviceID"), py::arg("alias"))
        .def("addEventEngine", py::overload_cast<const STI::Engine::EngineID&>(&LocalDevicePy::addEventEngine), py::arg("engineID"))
        //  .def("addAttribute", &LocalDevicePy::addAttribute)
        .def("addAttribute", 
                py::overload_cast<const std::string&, const std::string&>(&LocalDevicePy::addAttribute), 
                py::return_value_policy::reference, py::arg("key"), py::arg("initialValue"))
        //  .def("addAttribute", py::overload_cast<const std::string&, const std::string&, const pybind11::list&>(&LocalDevicePy::addAttribute))
        .def("addAttribute", 
                py::overload_cast<const std::string&, const std::string&, const std::vector<std::string>&>(&LocalDevicePy::addAttribute), 
                py::return_value_policy::reference, py::arg("key"), py::arg("initialValue"), py::arg("allowedValues"))
        .def("addAttributeRefreshGroup", &LocalDevicePy::addAttributeRefreshGroup, py::arg("keys"))
        .def("addMonitor",
                py::overload_cast<const std::string&>(&LocalDevicePy::addMonitor),
                py::return_value_policy::reference, py::arg("id"))
        .def("addMonitor",
                py::overload_cast<const std::shared_ptr<STI::Device::LocalMonitor>&>(&LocalDevicePy::addMonitor),
                py::return_value_policy::reference, py::arg("monitor"))
        .def("addAutoMonitor",
                &LocalDevicePy::addAutoMonitor,
                py::return_value_policy::reference,
                py::arg("id"), py::arg("updateInterval_s"), py::arg("updater"))
        
        .def("__addTask_Base", py::overload_cast<const std::shared_ptr<Task>&>(&LocalDevicePy::addTask), py::arg("task"))
        // .def("addTask", py::overload_cast<const std::shared_ptr<TaskPy>&>(&LocalDevicePy::addTask), py::arg("task"))
        .def("__addTask", py::overload_cast<const std::shared_ptr<STI::Python::TaskPy>&, const pybind11::object&>(&LocalDevicePy::addTask), py::arg("task"), py::arg("object"))
        .def("setPostProcessingWorkers", [](LocalDevicePy& self, py::object n) {
            if (!PyLong_Check(n.ptr()) || PyBool_Check(n.ptr()))
                throw py::type_error("Expected an integer worker count");
            try {
                processing(self)->setPostProcessingWorkers(n.cast<int>());
            }
            catch (const py::cast_error&) {
                throw py::value_error("Worker count out of range");
            }
        }, py::arg("n"))
        .def("configurePostProcessing", [](LocalDevicePy& self, std::size_t capacity, unsigned fetch, unsigned fit) {
            processing(self)->configure(capacity, fetch, fit);
        }, py::arg("capacity"), py::arg("fetchTimeoutMs"), py::arg("fitTimeoutMs"))
        .def("postProcessingState", [](LocalDevicePy& self) { return processing(self)->state(); })
        .def("pendingCollections", [](LocalDevicePy& self) {
            return processing(self)->pendingCollections();
        })
        .def("cancelCollection", [](LocalDevicePy& self, const STI::Engine::SequenceID& seqid,
                                     const std::string& requestId) {
            return processing(self)->cancelCollection(seqid, requestId);
        }, py::arg("seqid"), py::arg("requestId"))
        .def("cancelPostProcessing", [](LocalDevicePy& self, std::uint64_t run) {
            return processing(self)->cancel(run);
        }, py::arg("run"))
        .def("addPostProcessingSequenceTarget", [](LocalDevicePy& self, const std::string& name,
                std::function<py::object(std::shared_ptr<STI::Engine::SequenceResult>, py::object, py::object)> callback,
                const std::string& description,
                std::function<void(py::object, py::object)> onEntry) {
            auto device = std::dynamic_pointer_cast<STI::Device::LocalDevice>(self.getDevice());
            if (!device || !callback) throw std::invalid_argument("Expected a local device and callable");
            STI::Device::SequenceProgressFunction progress;
            if (onEntry) {
                progress = [hook = std::move(onEntry)](const STI::Engine::SequenceProgress& event,
                                                       const STI::Engine::AnalysisValue::Map& options) {
                    py::gil_scoped_acquire gil;
                    try {
                        hook(py::cast(event, py::return_value_policy::copy), STI::Python::pythonValue({options}));
                    }
                    catch (py::error_already_set& error) { throw std::runtime_error(error.what()); }
                };
            }
            return device->addPostProcessingSequenceTarget(name, [callback = std::move(callback)](
                    const std::shared_ptr<STI::Engine::SequenceResult>& snapshot,
                    const STI::Engine::AnalysisValue::Map& options) {
                py::gil_scoped_acquire gil;
                try {
                    auto result = callback(snapshot, STI::Python::pythonValue({options}), py::cast(snapshot->rows, py::return_value_policy::copy));
                    if (!py::isinstance<py::dict>(result))
                        throw std::invalid_argument("Sequence callback must return a dictionary");
                    STI::Utils::MetaData data;
                    for (auto [key, item] : result.cast<py::dict>()) {
                        if (!py::isinstance<py::str>(key))
                            throw std::invalid_argument("Sequence result keys must be strings");
                        auto name = key.cast<std::string>();
                        data.addMetaData(name, sequenceResultValue(item, name));
                    }
                    return data;
                }
                catch (py::error_already_set& error) { throw std::runtime_error(error.what()); }
            }, description, std::move(progress));
        }, py::arg("name"), py::arg("function"), py::arg("description") = "",
           py::kw_only(), py::arg("onEntry") = py::none())
        .def("addIsolatedPostProcessingTarget", [](LocalDevicePy& self, const std::string& name,
                const std::string& entry, const std::string& description, unsigned execution,
                unsigned startup, unsigned grace) {
            std::shared_ptr<STI::Device::PostProcessingManager> manager;
            self.getDevice()->getPostProcessingManager(manager);
            auto local = std::dynamic_pointer_cast<STI::Device::LocalPostProcessingManager>(manager);
            if (!local) throw std::runtime_error("Local post-processing unavailable");
            auto module = py::module_::import("stipy.stidevicepy.python.isolated");
            module.attr("validate")(entry, execution, startup, grace);
            module.attr("register_device")(py::cast(&self, py::return_value_policy::reference));
            return local->addTypedTarget(name, [entry, execution, startup, grace, weak = std::weak_ptr(local)](
                    const std::shared_ptr<STI::Engine::ShotResult>& shot, const STI::Utils::MetaData& options,
                    const STI::Engine::AnalysisValue::Map* typed) {
                py::gil_scoped_acquire gil;
                try {
                    py::dict args;
                    for (const auto& key : options.keys())
                        if (!typed || typed->find(key) == typed->end()) args[py::str(key)] = isolatedValue(options.getMetaData(key));
                    if (typed)
                        for (const auto& [key, value] : *typed) args[py::str(key)] = STI::Python::pythonValue(value);
                    auto canceled = py::cpp_function([weak] {
                        auto manager = weak.lock();
                        return !manager || manager->state().cancellationRequested;
                    });
                    auto manager = weak.lock();
                    if (!manager) throw std::runtime_error("Local post-processing unavailable");
                    auto timeout = py::cpp_function([weak, run = manager->state().run](const std::string& reason) {
                        if (auto owner = weak.lock()) owner->recordIsolatedTimeout(run, reason);
                    });
                    auto supervisor = py::module_::import("stipy.stidevicepy.python.isolated");
                    auto result = supervisor.attr("run")(entry, isolatedShot(*shot), args, execution, startup,
                                                         grace, canceled, timeout).cast<py::dict>();
                    STI::Utils::MetaData data;
                    for (auto [key, value] : result) {
                        auto name = key.cast<std::string>();
                        data.addMetaData(name, sequenceResultValue(value, name));
                    }
                    return data;
                } catch (py::error_already_set& error) {
                    throw std::runtime_error(py::str(error.value()).cast<std::string>());
                }
            }, description, true);
        }, py::arg("name"), py::arg("entry"), py::arg("description") = "", py::kw_only(),
           py::arg("executionTimeoutMs"), py::arg("startupTimeoutMs") = 10000, py::arg("graceMs") = 100)
        .def("stopPostProcessing", [](LocalDevicePy& self) {
            std::shared_ptr<STI::Device::PostProcessingManager> manager;
            self.getDevice()->getPostProcessingManager(manager);
            py::gil_scoped_release release;
            if (manager) manager->stop();
        })
        .def("addPostProcessingTarget", &LocalDevicePy::addPostProcessingTarget,
                py::arg("name"), py::arg("function"), py::arg("description") = "")
        .def("addMetadata",
            [](std::shared_ptr<LocalDevicePy>& self, const std::string& key, const pybind11::object& value) {
                self->addMetadata(key, value);
                return self;
            }, py::arg("key"), py::arg("value"))
        .def("setColor",
            [](std::shared_ptr<LocalDevicePy>& self, const std::string& color) {
                self->setColor(color);
                return self;
            }, py::arg("color"))
        .def("setDescription",
            [](std::shared_ptr<LocalDevicePy>& self, const std::string& description) {
                self->setDescription(description);
                return self;
            }, py::arg("description"))
        .def("setHelp",
            [](std::shared_ptr<LocalDevicePy>& self, const std::string& help) {
                self->setHelp(help);
                return self;
            }, py::arg("help"))
        .def("addVersionInfo",
                py::overload_cast<const STI::Device::VersionInfo&>(&LocalDevicePy::addVersionInfo),
                py::arg("version"))
        .def("addVersionInfo",
                py::overload_cast<const std::string&, const std::string&>(&LocalDevicePy::addVersionInfo),
                py::arg("component"), py::arg("version"))

        .def("log", py::overload_cast<>(&LocalDevicePy::log))
        .def("log", py::overload_cast<const std::string&>(&LocalDevicePy::log), py::arg("name"))
        .def("partner", py::overload_cast<const STI::Device::DeviceID&>(&LocalDevicePy::partner), py::arg("deviceID"))
        .def("partner", py::overload_cast<const std::string&>(&LocalDevicePy::partner), py::arg("alias"))
        .def("makeVirtualFileHolder", &LocalDevicePy::makeVirtualFileHolder, py::arg("path"), py::arg("filename"))
        .def("makeFileResult", &LocalDevicePy::makeFileResult,
                py::arg("data"), py::arg("filename"), py::arg("path") = "", py::arg("storage") = "virtual")
        .def("makeImageResult", &LocalDevicePy::makeImageResult,
                py::arg("data"), py::arg("filename"), py::arg("width") = 0, py::arg("height") = 0,
                py::arg("path") = "", py::arg("storage") = "memory", py::arg("encoding") = "",
                py::arg("format") = "", py::arg("mode") = "")

        .def("getMessageReceiver", &LocalDevicePy::getMessageReceiver)
        ;

}
