
#include "DevicePy.h"

#include <sti/device/Attribute.h>
#include <sti/device/DeviceID.h>
#include <sti/device/DeviceMessageDispatcher.h>
#include "ChannelManagerPy.h"
#include <sti/device/ChannelManager.h>
#include <sti/device/DeviceCollection.h>
#include <sti/device/ProfileManager.h>
#include <sti/device/TaskManager.h>
#include <sti/device/VersionManager.h>
#include <sti/device/PostProcessingManager.h>
#include <sti/engine/EventEngineScheduler.h>
#include <sti/utils/MixedValue.h>
// #include "EventEngineSchedulerPy.h"
#include "AttributeManagerPy.h"
#include "MonitorManagerPy.h"
#include "PersistenceManagerPy.h"

#include <pybind11/pybind11.h>
namespace py = pybind11;

using STI::Python::DevicePy;
using STI::Python::ChannelManagerPy;
using STI::Device::ChannelManager;
using STI::Python::DeviceCollectionPy;
// using STI::Python::EventEngineSchedulerPy;
using STI::Python::AttributeManagerPy;
using STI::Device::AttributeManager;
using STI::Python::MonitorManagerPy;
using STI::Device::MonitorManager;
using STI::Python::PersistenceManagerPy;
using STI::Device::PersistenceManager;
using STI::Engine::EventEngineScheduler;
using STI::Utils::MixedValue;
using STI::Utils::MixedValueType;
using STI::Device::ProfileManager;
using STI::Device::LogManager;
using STI::Device::VersionManager;


DevicePy::DevicePy(const std::shared_ptr<STI::Device::Device>& device)
: device_(device)
{
}

//DevicePy::~DevicePy()
//{
//}

void DevicePy::setDevice(const std::shared_ptr<STI::Device::Device>& device)
{
    device_ = device;
}

std::shared_ptr<STI::Device::Device> DevicePy::getDevice()
{
    return currentDevice();
}

const STI::Device::DeviceID DevicePy::getID() const
{
    auto device = currentDevice();
    if (device != 0) {
        return device->getID();
    }

    STI::Device::DeviceID dummy;
    return dummy;
}

std::vector<STI::Device::PartnerDeviceInfo> DevicePy::getPartnerDevices() const
{
    auto device = currentDevice();
    std::vector<STI::Device::PartnerDeviceInfo> partners;

    if (device != 0) {
        device->getPartnerDevices(partners);
    }

    return partners;
}

void DevicePy::kill()
{
    auto device = currentDevice();
    if (device != 0) {
        return device->kill();
    }
}

bool DevicePy::refresh()
{
    auto device = currentDevice();
    if (device != 0) {
        return device->refresh();
    }
    return false;
}

std::shared_ptr<STI::Python::DeviceCollectionPy> DevicePy::getDeviceCollection()
{
    auto device = currentDevice();
    std::shared_ptr<STI::Device::DeviceCollection> collection;
    std::shared_ptr<STI::Python::DeviceCollectionPy> wrapper;

    if (device != 0) {
        device->getCollection(collection);
    }

    if (collection != 0) {
        wrapper = std::make_shared<DeviceCollectionPy>(collection);
    }

    return wrapper;
}

std::shared_ptr<STI::Device::DeviceMessageDispatcher> DevicePy::getMessageDispatcher()
{
    auto device = currentDevice();
    std::shared_ptr<STI::Device::DeviceMessageDispatcher> dispatcher;
    
    if (device != 0) {
        device->getMessageDispatcher(dispatcher);
    }

    return dispatcher;
}

std::shared_ptr<EventEngineScheduler> DevicePy::getEngineScheduler()
{
    auto device = currentDevice();
    std::shared_ptr<STI::Engine::EventEngineScheduler> scheduler;

    if (device != 0) {
        device->getEngineScheduler(scheduler);
    }
    
    return scheduler;
}

std::shared_ptr<ChannelManagerPy> DevicePy::getChannelManager()
{
    auto device = currentDevice();
    std::shared_ptr<ChannelManager> manager;
    std::shared_ptr<ChannelManagerPy> wrapper;

    if (device != 0) {
        device->getChannelManager(manager);
    }

    if (manager != 0) {
        wrapper = std::make_shared<ChannelManagerPy>(manager);
    }

    return wrapper;
}


std::shared_ptr<AttributeManagerPy> DevicePy::getAttributeManager()
{
    auto device = currentDevice();
    std::shared_ptr<AttributeManager> manager;
    std::shared_ptr<AttributeManagerPy> wrapper;

    if (device != 0) {
        device->getAttributeManager(manager);
    }

    if (manager != 0) {
        wrapper = std::make_shared<AttributeManagerPy>(manager);
    }

    return wrapper;
}

std::shared_ptr<MonitorManagerPy> DevicePy::getMonitorManager()
{
    auto device = currentDevice();
    std::shared_ptr<MonitorManager> manager;

    if (device != 0) {
        device->getMonitorManager(manager);
    }

    if (manager != 0) {
        return std::make_shared<MonitorManagerPy>(manager);
    }

    return nullptr;
}

std::shared_ptr<PersistenceManagerPy> DevicePy::getPersistenceManager()
{
    auto device = currentDevice();
    std::shared_ptr<STI::Device::PersistenceManager> manager;
    std::shared_ptr<STI::Python::PersistenceManagerPy> wrapper;

    if (device != 0) {
        device->getPersistenceManager(manager);
    }

    if (manager != 0) {
        wrapper = std::make_shared<PersistenceManagerPy>(manager);
    }

    return wrapper;
}

std::shared_ptr<ProfileManager> DevicePy::getProfileManager()
{
    auto device = currentDevice();
    std::shared_ptr<ProfileManager> manager;

    if (device != 0) {
        device->getProfileManager(manager);
    }

    return manager;
}

std::shared_ptr<STI::Device::TaskManager> DevicePy::getTaskManager()
{
    auto device = currentDevice();
    std::shared_ptr<STI::Device::TaskManager> manager;

    if (device != 0) {
        device->getTaskManager(manager);
    }

    return manager;
}

std::shared_ptr<STI::Device::LogManager> DevicePy::getLogManager()
{
    auto device = currentDevice();
    std::shared_ptr<LogManager> manager;

    if (device != 0) {
        device->getLogManager(manager);
    }

    return manager;
}

std::shared_ptr<STI::Device::VersionManager> DevicePy::getVersionManager()
{
    auto device = currentDevice();
    std::shared_ptr<VersionManager> manager;

    if (device != 0) {
        device->getVersionManager(manager);
    }

    return manager;
}

std::pair<std::string, std::uint64_t> DevicePy::getAnalysisCursor()
{
    std::shared_ptr<STI::Device::PostProcessingManager> manager;
    if (!device_ || !device_->getPostProcessingManager(manager) || !manager) return {};
    auto cursor = manager->analysisCursor();
    return {cursor.incarnation, cursor.order};
}

std::vector<STI::Device::PostProcessingTargetInfo> DevicePy::getPostProcessingSequenceTargets()
{
    auto device = currentDevice();
    std::shared_ptr<STI::Device::PostProcessingManager> manager;
    if (device != 0 && device->getPostProcessingManager(manager) && manager != 0) {
        return manager->getPostProcessingSequenceTargets();
    }

    return {};
}

std::vector<STI::Device::PostProcessingTargetInfo> DevicePy::getPostProcessingTargets()
{
    auto device = currentDevice();
    std::shared_ptr<STI::Device::PostProcessingManager> manager;
    if (device != 0 && device->getPostProcessingManager(manager) && manager != 0) {
        return manager->getPostProcessingTargets();
    }

    return {};
}

bool DevicePy::write(short channel, const pybind11::object& value)
{
    MixedValuePy valuepy(value);
    return write(channel, valuepy);
}

bool DevicePy::write(short channel, const MixedValuePy& valuepy)
{
    auto device = currentDevice();
    return (device != 0) && device->write(channel, valuepy.getMixedValue());
}

pybind11::object DevicePy::read(short channel)
{
    return read(channel, pybind11::none());
}

pybind11::object DevicePy::read(short channel, const pybind11::object& value)
{
    MixedValuePy valuepy(value);
    return read(channel, valuepy);
}

pybind11::object DevicePy::read(short channel, const MixedValuePy& valuepy)
{
    auto device = currentDevice();
    MixedValue data;

    bool success = (device != 0) && device->read(channel, valuepy.getMixedValue(), data);

    if (success) {
        pybind11::gil_scoped_acquire acquire;
        return MixedValuePy::convertReadResult(data);
    }
    return py::none();
}

void DevicePy::stopRW()
{
    auto device = currentDevice();
    if (device != 0) {
        device->stopRW();
    }
}

pybind11::dict DevicePy::metadata() const
{
    auto device = currentDevice();
    pybind11::dict values;

    if (device == 0) {
        return values;
    }

    const auto& metaData = device->getMetaData();

    if (!metaData.isType(MixedValueType::Vector)) {
        return values;
    }

    for (const auto& tuple : metaData.getVector()) {
        if (!tuple.isType(MixedValueType::Vector)) {
            continue;
        }

        const auto& entry = tuple.getVector();

        if (entry.size() != 2 || !entry.at(0).isType(MixedValueType::String)) {
            continue;
        }

        MixedValuePy value(entry.at(1));
        values[entry.at(0).getString().c_str()] = value.getValue_py();
    }

    return values;
}

pybind11::object DevicePy::metadata(const std::string& key) const
{
    auto device = currentDevice();
    if (device != 0) {
        MixedValuePy value(device->getMetaData(key));
        return value.getValue_py();
    }

    return pybind11::none();
}

std::string DevicePy::getAttribute(const std::string& key)
{
    auto device = currentDevice();
    if (device != 0) {
        return device->getAttribute(key);
    }
    return "";
}

bool DevicePy::getAttribute(const std::string& key, std::shared_ptr<STI::Device::Attribute>& attribute)
{
    auto device = currentDevice();
    if (device != 0) {
        return device->getAttribute(key, attribute);
    }
    return false;
}

bool DevicePy::setAttribute(const std::string& key, const std::string& value)
{
    auto device = currentDevice();
    if (device != 0) {
        return device->setAttribute(key, value);
    }
    return false;
}

bool DevicePy::refreshAttribute(const std::string& key)
{
    auto device = currentDevice();
    std::shared_ptr<AttributeManager> manager;

    if (device != 0) {
        device->getAttributeManager(manager);
    }

    if (manager != 0) {
        return manager->refreshValue(key);
    }
    return false;
}

void DevicePy::refreshAttributes()
{
    auto device = currentDevice();
    std::shared_ptr<AttributeManager> manager;

    if (device != 0) {
        device->getAttributeManager(manager);
    }

    if (manager != 0) {
        manager->refreshValues();
    }
}
