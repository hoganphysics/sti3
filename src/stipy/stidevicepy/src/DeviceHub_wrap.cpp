#include <sti/LocalDeviceHub.h>
#include "DevicePy.h"
#include "NodeWalkerPy.h"
#include <sti/network/HubID.h>

#include <sti/NetworkDeviceHub.h>

#include <set>
#include <sstream>
#include <memory>

#include <pybind11/pybind11.h>
#include <pybind11/stl_bind.h>
#include <pybind11/cast.h>
#include <pybind11/stl.h>

namespace py = pybind11;

using STI::Device::DeviceID;
using STI::Network::HubID;
using STI::Network::LocalDeviceHub;
using STI::Network::NetworkDeviceHub;

using STI::Python::NodeWalkerPy;
using STI::Python::HubGraphNodePy;
using STI::Python::DeviceGraphNodePy;


void init_DeviceHub(py::module& m) 
{
    py::class_<HubGraphNodePy>(m, "HubGraphNode")
        .def("getHubID", &HubGraphNodePy::getHubID)
        .def("getNodes", &HubGraphNodePy::getNodes)
        .def("__repr__",
            [](const HubGraphNodePy& self) {
                std::stringstream s;
                s << "HubGraphNode (" << self.getHubID().getID() << ") \n";
                return s.str();
            })
        ;

    py::class_<NodeWalkerPy>(m, "NodeWalker")
        .def("getNode", &NodeWalkerPy::getNode)
        .def("getConnections", &NodeWalkerPy::getConnections)
        .def("__repr__",
            [](const NodeWalkerPy& self) {
                std::stringstream s;
                s << "NodeWalker (" << self.getNode().getHubID().getID() << ") \n";
                for(const auto& connection : self.getConnections()) {
                    s << "* " << connection.getNode().getHubID().getID() << "\n";
                }
                return s.str();
            })
        ;
    
    py::class_<DeviceGraphNodePy>(m, "DeviceGraphNode")
        .def("getID", &DeviceGraphNodePy::getID)
        .def("getNode", &DeviceGraphNodePy::getNode)
        .def("getOutConnections", &DeviceGraphNodePy::getOutConnections)
        .def("__repr__",
            [](const DeviceGraphNodePy& self) {
                std::stringstream s;
                s << "DeviceGraphNode (" << self.getID().getID() << ") \n";
                for(const auto& connection : self.getOutConnections()) {
                    s << "* " << connection.getID() << "\n";
                }
                return s.str();
            })
        ;

    // py::class_<LocalDeviceHub::HubNodeWalker::NodeType::DirectedGraphNodeType, 
    //             std::unique_ptr<LocalDeviceHub::HubNodeWalker::NodeType::DirectedGraphNodeType>>(m, "DeviceDirectedGraphNode")
    //     .def(py::init<>())
    //     .def_readonly("id", &LocalDeviceHub::HubNodeWalker::NodeType::DirectedGraphNodeType::id)
    //     .def_readonly("node", &LocalDeviceHub::HubNodeWalker::NodeType::DirectedGraphNodeType::node)
    //     .def_readonly("outConnections", &LocalDeviceHub::HubNodeWalker::NodeType::DirectedGraphNodeType::outConnections)
    //     ;

    // py::class_<LocalDeviceHub::HubNodeWalker::NodeType>(m, "DeviceDirectedGraphHub")
    //     .def(py::init<>())
    //     .def_readonly("id", &LocalDeviceHub::HubNodeWalker::NodeType::id)
    //     .def_readonly("nodes", &LocalDeviceHub::HubNodeWalker::NodeType::nodes)
    //     // ...existing code...
    //     .def_property_readonly("nodes", [](const LocalDeviceHub::HubNodeWalker::NodeType &self) {
    //         std::vector<std::shared_ptr<LocalDeviceHub::HubNodeWalker::NodeType::DirectedGraphNodeType>> result;
    //         result.reserve(self.nodes.size());
    //         for (auto &node : self.nodes) {
    //             // Convert each unique_ptr to a shared_ptr (or raw pointer) before returning
    //             result.push_back(std::shared_ptr<LocalDeviceHub::HubNodeWalker::NodeType::DirectedGraphNodeType>(node.get()));
    //         }
    //         return result;
    //     })
    //     // ...existing code...
    //     ;

    // py::class_<LocalDeviceHub::HubNodeWalker, std::unique_ptr<LocalDeviceHub::HubNodeWalker>>(m, "HubNodeWalker")
    //     .def(py::init<>())
    //     // .def_readonly("node", &LocalDeviceHub::HubNodeWalker::node)
    //     .def("node",[](LocalDeviceHub::HubNodeWalker& self) {
    //         return self.node;
    //     })
    //     .def_readonly("connections", &LocalDeviceHub::HubNodeWalker::connections)
    //     ;


     py::class_<LocalDeviceHub, std::shared_ptr<LocalDeviceHub>>(m, "LocalDeviceHub")
        // .def(py::init<const std::string&, const std::string&, unsigned short>(), 
        //                 py::arg("name"), py::arg("address"), py::arg("module") )
        .def(py::init<const HubID&>(), py::arg("hubID") )
        .def("addDevice",
            [](LocalDeviceHub& self, const std::shared_ptr<STI::Python::DevicePy>& devicePy)->bool {
                if (devicePy != 0) {
                    return self.addDevice(devicePy->getDevice());
                }
                return true;
            })
        .def("removeDevice", &LocalDeviceHub::removeDevice)
        .def("getDevice",
            [](LocalDeviceHub& self, const DeviceID& id) {
                std::shared_ptr<STI::Device::Device> device;

                if (self.getNode(id, device) && device != 0) {
                    auto devicePy = std::make_shared<STI::Python::DevicePy>(device);
                    return devicePy;
                }
                return std::make_shared<STI::Python::DevicePy>();
            })
        .def("getNodeIDs", [](const LocalDeviceHub& self){
            std::set<DeviceID> ids;
            self.getNodeIDs(ids);
            return ids;
        })
        .def("numberOfNodes", &LocalDeviceHub::numberOfNodes)
        .def("refresh", [](LocalDeviceHub& self) {
            py::gil_scoped_release release;
            return self.refresh();
        })
        .def("getID", &LocalDeviceHub::getID)
        .def("getHubIDs", [](const LocalDeviceHub& self){
            std::set<HubID> ids;
            self.getHubIDs(ids);
            return ids;
        })
        .def("containsHub", &LocalDeviceHub::containsHub)
        // .def("disconnect", &LocalDeviceHub::disconnect)
        .def("disconnect", py::overload_cast<>(&LocalDeviceHub::disconnect))
        .def("disconnect", py::overload_cast<const HubID&>(&LocalDeviceHub::disconnect), py::arg("hubID"))


        .def("walk", [](LocalDeviceHub& self) {
            LocalDeviceHub::HubNodeWalker walker;
            self.walk(walker);
            return NodeWalkerPy(walker);
        })
        .def("__repr__",
            [](const LocalDeviceHub& hub) {
                std::stringstream s;
                s << "LocalDeviceHub (" << hub.getID().getID() << ") \n" 
                        << "Nodes: " << hub.numberOfNodes();
                return s.str();
            })
        ;
    
    ;
    

    m.def("connect", &LocalDeviceHub::connect, "Connect two hubs");

    py::class_<NetworkDeviceHub::PersistenceOptions>(m, "PersistenceOptions")
        .def(py::init<bool, bool>(), py::arg("bindToRootContext"), py::arg("bindToTargetContexts"))
        .def(py::init<>())
        .def_readwrite("bindToRootContext", &NetworkDeviceHub::PersistenceOptions::bindToRootContext)
        .def_readwrite("bindToTargetContexts", &NetworkDeviceHub::PersistenceOptions::bindToTargetContexts)
        ;

    using STI::Network::HubLifetime;
    py::enum_<HubLifetime>(m, "HubLifetime")
        .value("Persistent", HubLifetime::Persistent)
        .value("Transient", HubLifetime::Transient);

    py::class_<NetworkDeviceHub, std::shared_ptr<NetworkDeviceHub>>(m, "NetworkDeviceHub")
        .def(py::init<const std::string&, const STI::Utils::Configuration&, HubLifetime>(),
             py::arg("nameServiceAddress"), py::arg("config"), py::arg("lifetime"))
        .def(py::init<const std::string&>(), py::arg("nameServiceAddress") )
        .def(py::init<const std::string&, const STI::Utils::Configuration&>(), py::arg("nameServiceAddress"), py::arg("config") ) 
        .def(py::init<const STI::Utils::Configuration&>(), py::arg("config") ) 

        .def(py::init<const HubID&, const std::string&>(), py::arg("hubID"), py::arg("nameServiceAddress") )
        .def(py::init<const HubID&, const std::string&, const STI::Utils::Configuration&>(), 
                    py::arg("hubID"), py::arg("nameServiceAddress"), py::arg("config") )
        .def(py::init<const HubID&, const STI::Utils::Configuration&>(), py::arg("hubID"), py::arg("config") )

        // .def(py::init<const std::string&, const std::string&, unsigned short, const std::string&>(), 
        //                 py::arg("name"), py::arg("address"), py::arg("module"), py::arg("nameServiceAddress") )
        .def("connect", &NetworkDeviceHub::connect)
        .def("addDevice", 
            [](NetworkDeviceHub& self, const std::shared_ptr<STI::Python::DevicePy>& devicepy) {
                if (devicepy != 0) {
                    return self.addDevice(devicepy->getDevice());
                }
                return false;
            })
        .def("getDeviceIDs", 
            [](const NetworkDeviceHub& self) {
                std::set<STI::Device::DeviceID> ids;
                self.getDeviceIDs(ids);
                return ids;
            })
        .def("getID", &NetworkDeviceHub::getID)
        .def("getIDs", 
            [](const NetworkDeviceHub& self) {
            std::set<STI::Device::DeviceID> ids;
            self.getDeviceIDs(ids);
            return ids;
        })
        .def("findHub", 
            [](NetworkDeviceHub& self, const STI::Device::DeviceID& deviceID) {
                STI::Network::HubID hubID;
                bool found = self.findHub(deviceID, hubID);

                if (!found) {
                    hubID = STI::Network::HubID();
                    throw py::key_error("DeviceID not found on any Hub");
                }

                return hubID;
            })
        // .def("run", py::overload_cast<bool>(&NetworkDeviceHub::run), py::arg("block") = true)
        .def("getPersistenceOptions", &NetworkDeviceHub::getPersistenceOptions)
        .def("setPersistenceOptions", [](NetworkDeviceHub& self, NetworkDeviceHub::PersistenceOptions& options) {
            self.getPersistenceOptions() = options;
        })
        .def("run", 
            [](NetworkDeviceHub& self, bool block = true) {
                py::gil_scoped_release release;
                return self.run(block);
            })
        .def("refresh", [](NetworkDeviceHub& self) {
            py::gil_scoped_release release;
            return self.refresh();
        })
        .def("shutdown", &NetworkDeviceHub::shutdown)
        .def("disconnect", &NetworkDeviceHub::disconnect)
        .def("walk", [](NetworkDeviceHub& self) {
            LocalDeviceHub::HubNodeWalker walker;
            self.walk(walker);
            return NodeWalkerPy(walker);
        })
        .def("printNetwork", py::overload_cast<>(&NetworkDeviceHub::printNetwork))
        .def("printNetwork", py::overload_cast<const std::string&>(&NetworkDeviceHub::printNetwork), py::arg("baseContext"))
        ;

}
