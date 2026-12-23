

#include"DeviceMessageReceiverPy.h"
#include <sti/device/DeviceMessage.h>

#include <memory>

#include <pybind11/pybind11.h>
#include <pybind11/functional.h>
#include <pybind11/stl.h>
#include <pybind11/cast.h>
namespace py = pybind11;

using STI::Python::DeviceMessageReceiverPy;


void init_DeviceMessageReceiver(py::module& m) 
{

    // Refresh, CollectionUpdate, 
	// ChannelUpdate, ChannelsRefresh, 
	// AttributeUpdate, AttributesRefresh, 
	// MonitorUpdate, 
	// EngineJobUpdate,
	// EngineScheduler, 
	// EngineParser,
	// EngineStatus,
	// Unknown 

    py::class_<DeviceMessageReceiverPy, std::shared_ptr<DeviceMessageReceiverPy>>(m, "DeviceMessageReceiver")
        .def("__addAnalysisPreviewListener", [](DeviceMessageReceiverPy& self,
                const STI::Device::DeviceID& source, const std::string& name,
                std::function<void(const std::shared_ptr<STI::Device::AnalysisPreviewMessage>&)> handler) {
            self.addAnalysisPreviewListener(source, name, [handler = std::move(handler)](const auto& message) {
                py::gil_scoped_acquire gil;
                try { handler(message); }
                catch (py::error_already_set& e) { e.discard_as_unraisable("Sequence analysis listener"); }
            });
        },
             py::arg("sourceDeviceID"), py::arg("listenerName"), py::arg("handler"))
        .def("__addSequenceUpdateListener", [](DeviceMessageReceiverPy& self,
                const STI::Device::DeviceID& source, const std::string& name,
                std::function<void(const std::shared_ptr<STI::Device::SequenceAnalysisUpdateMessage>&)> handler) {
            self.addSequenceUpdateListener(source, name, [handler = std::move(handler)](const auto& message) {
                py::gil_scoped_acquire gil;
                try { handler(message); }
                catch (py::error_already_set& e) { e.discard_as_unraisable("Sequence analysis listener"); }
            });
        },
             py::arg("sourceDeviceID"), py::arg("listenerName"), py::arg("handler"))
        .def("__addSequenceCompleteListener", [](DeviceMessageReceiverPy& self,
                const STI::Device::DeviceID& source, const std::string& name,
                std::function<void(const std::shared_ptr<STI::Device::SequencePostProcessingCompleteMessage>&)> handler) {
            self.addSequenceCompleteListener(source, name, [handler = std::move(handler)](const auto& message) {
                py::gil_scoped_acquire gil;
                try { handler(message); }
                catch (py::error_already_set& e) { e.discard_as_unraisable("Sequence completion listener"); }
            });
        },
             py::arg("sourceDeviceID"), py::arg("listenerName"), py::arg("handler"))
        .def("__addRefreshListener", &DeviceMessageReceiverPy::addRefreshListener, 
                                            py::arg("sourceDeviceID"), py::arg("listenerName"), py::arg("handler") )
        .def("__addCollectionUpdateListener", &DeviceMessageReceiverPy::addCollectionUpdateListener, 
                                            py::arg("sourceDeviceID"), py::arg("listenerName"), py::arg("handler") )
        .def("__addChannelUpdateListener", &DeviceMessageReceiverPy::addChannelUpdateListener, 
                                            py::arg("sourceDeviceID"), py::arg("listenerName"), py::arg("handler") )
        .def("__addAttributeUpdateListener", &DeviceMessageReceiverPy::addAttributeUpdateListener, 
                                            py::arg("sourceDeviceID"), py::arg("listenerName"), py::arg("handler") )
        .def("__addMonitorUpdateListener", &DeviceMessageReceiverPy::addMonitorUpdateListener,
                                            py::arg("sourceDeviceID"), py::arg("listenerName"), py::arg("handler") )
        .def("__addMonitorStatusUpdateListener", &DeviceMessageReceiverPy::addMonitorStatusUpdateListener,
                                            py::arg("sourceDeviceID"), py::arg("listenerName"), py::arg("handler") )
        .def("__addTaskUpdateListener", &DeviceMessageReceiverPy::addTaskUpdateListener,
                                            py::arg("sourceDeviceID"), py::arg("listenerName"), py::arg("handler") )
        .def("__addEngineJobUpdateDeviceListener", &DeviceMessageReceiverPy::addEngineJobUpdateListener, 
                                            py::arg("sourceDeviceID"), py::arg("listenerName"), py::arg("handler") )
        .def("__addEngineSchedulerMessageListener", &DeviceMessageReceiverPy::addEngineSchedulerMessageListener, 
                                            py::arg("sourceDeviceID"), py::arg("listenerName"), py::arg("handler") )
        .def("__addEngineStateMessageListener", &DeviceMessageReceiverPy::addEngineStateMessageListener, 
                                            py::arg("sourceDeviceID"), py::arg("listenerName"), py::arg("handler") )
        .def("removeListener", &DeviceMessageReceiverPy::removeListener, py::arg("sourceDeviceID"), py::arg("type"), py::arg("listenerName") )
        .def("clearListeners", &DeviceMessageReceiverPy::clearListeners)
        ;

}
