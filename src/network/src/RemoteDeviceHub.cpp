#include "RemoteDeviceHub.h"
#include "NetworkConvert.h"
#include "convert/Convert_HubNodeWalker.h"

#include "NetworkDeviceHubWrapper.h"
#include "TDeviceRefInterface.h"

#include <sti/network/DeviceHub.h>
#include <sti/network/HubID.h>
#include <sti/network/HubTrace.h>

#include "generated/orbTypes.h"

using STI::Network::HubID;
using STI::Network::DeviceHub;
using STI::Network::RemoteDeviceHub;
using STI::Network::HubID;
using STI::Network::HubTrace;
using STI::Network::convert;
using STI::Network::TDeviceRefInterface;
using STI::Network::NetworkDeviceHubWrapper;
using STI::TNetwork::TDeviceHubID;
using STI::Network::NodeWalker;


RemoteDeviceHub::RemoteDeviceHub(::STI::TNetwork::TDeviceHub_var deviceHub)
: STI::TNetwork::TReferenceHolder<STI::TNetwork::TDeviceHub>(deviceHub)
{
	// Probe before installing the proxy. A failed narrow is not proof of legacy.
	using namespace STI::TNetwork;
	try {
		omniORB::setClientCallTimeout(deviceHub, 1500);
		TDeviceHubID_var id = deviceHub->deviceHubID();
		hubID = convert<TDeviceHubID, HubID>(id);
		if (!deviceHub->_is_a(TDeviceHubWithPolicy::_PD_repoId)) {
			registration = Policy::Legacy;
			return;
		}
		TDeviceHubWithPolicy_var extended = TDeviceHubWithPolicy::_narrow(deviceHub);
		if (CORBA::is_nil(extended)) return;
		omniORB::setClientCallTimeout(extended, 1500);
		THubPolicy_var result = extended->registrationPolicy();
		incarnation = result->incarnationID.in();
		if (!incarnation.empty()) {
			registration = result->lifetime == Persistent ? Policy::Persistent : Policy::Transient;
		}
	}
	catch (const CORBA::Exception&) {
		// Preserve connectivity if only policy discovery failed. Retry on refresh.
	}
}

bool RemoteDeviceHub::sameInstance(const RemoteDeviceHub& other) const
{
	auto ref = getTRef();
	auto candidate = other.getTRef();
	return !CORBA::is_nil(ref) && !CORBA::is_nil(candidate) &&
		ref->_is_equivalent(candidate) && incarnation == other.incarnation &&
		registration == other.registration;
}


bool RemoteDeviceHub::addHub(const HubID& id, const std::shared_ptr<DeviceHub>& hub)
{
	auto ref = getTRef();
	if (CORBA::is_nil(ref)) return false;

	STI::TNetwork::TDeviceHub_var tDeviceHubRef;

	if (!NetworkDeviceHubWrapper::getTDeviceHubReference(hub, tDeviceHubRef)) {
		return false;
	}

	STI::TNetwork::TDeviceHub_var tDeviceHubRefvar = tDeviceHubRef;

	bool success = false;

	try {
		success = ref->addHub(convert<HubID, TDeviceHubID>(id), tDeviceHubRefvar);	//remote call
	}
	catch (CORBA::TRANSIENT&) {
	}
	catch (CORBA::SystemException& ex) {
		std::string temp = ex._name();
	}
	catch (CORBA::Exception&)
	{
	}

	return success;
}


bool RemoteDeviceHub::removeHub(const HubID& id)
{
	auto ref = getTRef();
	if (CORBA::is_nil(ref)) return false;

	bool success = false;

	try {
		success = ref->removeHub(
			convert<STI::Network::HubID, STI::TNetwork::TDeviceHubID>(id)
		);	//remote call
	}
	catch (CORBA::TRANSIENT&) {
	}
	catch (CORBA::SystemException&) {
	}
	catch (CORBA::Exception&)
	{
	}

	return success;
}


bool RemoteDeviceHub::removeNode(const STI::Device::DeviceID& id, const HubTrace& trace)
{
	std::unique_lock<std::mutex> hubLock(hubMutex);

	if (isDisabled()) return false;

	bool success = false;

	try {
		success = getTRef()->removeNode(
			convert<STI::Device::DeviceID, STI::TNetwork::TDeviceID>(id),
			convert<STI::Network::HubTrace, STI::TNetwork::TDeviceHubTrace>(trace)
		);	//remote call
	}
	catch (CORBA::TRANSIENT&) {
	}
	catch (CORBA::SystemException&) {
	}
	catch (CORBA::Exception&)
	{
	}

	return success;
}


bool RemoteDeviceHub::refresh(const HubTrace& trace)
{
	std::unique_lock<std::mutex> hubLock(hubMutex);

	if (isDisabled()) return false;

	bool success = false;

	try {
		success = getTRef()->refreshNetwork(
			convert<STI::Network::HubTrace, STI::TNetwork::TDeviceHubTrace>(trace)
		);	//remote call
	}
	catch (CORBA::TRANSIENT&) {
	}
	catch (CORBA::SystemException&) {
	}
	catch (CORBA::Exception&)
	{
	}

	return success;
}


bool RemoteDeviceHub::distribute(const STI::Device::DeviceID& id,
	const typename std::shared_ptr<STI::Device::Device>& node,
	const HubTrace& trace, const HubID& first)
{
	std::unique_lock<std::mutex> hubLock(hubMutex);

	if (isDisabled()) return false;

	bool success = false;

	STI::TNetwork::TDevice_var tDevice;

	if (!TDeviceRefInterface::getTDeviceReference(node, tDevice)) {
			return false;
	}

	try {
		success = getTRef()->distribute(
			convert<STI::Device::DeviceID, STI::TNetwork::TDeviceID>(id),
			tDevice,
			convert<STI::Network::HubTrace, STI::TNetwork::TDeviceHubTrace>(trace),
			convert<STI::Network::HubID, STI::TNetwork::TDeviceHubID>(first)

		);	//remote call
	}
	catch (CORBA::TRANSIENT&) {
	}
	catch (CORBA::SystemException&) {
	}
	catch (CORBA::Exception&)
	{
	}

	return success;
}

bool RemoteDeviceHub::distributeNodes(const HubID& targetHub)
{
	// Both peers may request devices at once. Each request calls back into
	// distribute(), which needs the other proxy's mutex.
	auto ref = getTRef();
	if (CORBA::is_nil(ref)) return false;

	bool success = false;

	try {
		success = ref->distributeNodes(
			convert<STI::Network::HubID, STI::TNetwork::TDeviceHubID>(targetHub)
		);	//remote call
	}
	catch (CORBA::TRANSIENT&) {
	}
	catch (CORBA::SystemException&) {
	}
	catch (CORBA::Exception&)
	{
	}
	
	return success;
}

bool RemoteDeviceHub::redistributeNodes(const HubTrace& trace)
{
	std::unique_lock<std::mutex> hubLock(hubMutex);

	if (isDisabled()) return false;

	bool success = false;

	try {
		success = getTRef()->redistributeNodes(
			convert<STI::Network::HubTrace, STI::TNetwork::TDeviceHubTrace>(trace)
		);	//remote call
	}
	catch (CORBA::TRANSIENT&) {
	}
	catch (CORBA::SystemException&) {
	}
	catch (CORBA::Exception&)
	{
	}

	return success;
}

const HubID& RemoteDeviceHub::getID() const
{
	return hubID;
}

bool RemoteDeviceHub::hasNodeID(const STI::Device::DeviceID& id) const
{
	std::unique_lock<std::mutex> hubLock(hubMutex);

	if (isDisabled()) return false;

	bool found = false;

	try {
		found = getTRef()->hasNodeID(
			convert<STI::Device::DeviceID, STI::TNetwork::TDeviceID>(id)
		);	//remote call
	}
	catch (CORBA::TRANSIENT&) {
	}
	catch (CORBA::SystemException&) {
	}
	catch (CORBA::Exception&)
	{
	}

	return found;
}

bool RemoteDeviceHub::ping() const
{
	auto ref = getTRef();
	if (CORBA::is_nil(ref)) return false;

	bool isAlive = false;

	try {
		isAlive = ref->ping();	//remote call
	}
	catch (CORBA::TRANSIENT&) {
	}
	catch (CORBA::SystemException&) {
	}
	catch (CORBA::Exception&)
	{
	}
	return isAlive;
}

bool RemoteDeviceHub::isConnectedTo(const HubID& id) const
{
	auto ref = getTRef();
	if (CORBA::is_nil(ref)) return false;

	bool connected = false;

	try {
		connected = ref->isConnectedTo(
			convert<STI::Network::HubID, STI::TNetwork::TDeviceHubID>(id)
		);	//remote call
	}
	catch (CORBA::TRANSIENT&) {
	}
	catch (CORBA::SystemException&) {
	}
	catch (CORBA::Exception&)
	{
	}

	return connected;
}

void RemoteDeviceHub::walk(NodeWalker<STI::Device::DeviceID, STI::Device::Device>& root, const HubTrace& trace) const
{
	std::unique_lock<std::mutex> hubLock(hubMutex);

	if (isDisabled()) return;

	bool success = false;

	//convert in values
	STI::TNetwork::TNodeWalker_var tRoot(new STI::TNetwork::TNodeWalker);

	tRoot->connections.length(0);

	convert<STI::Network::DeviceHub::HubNodeWalker, STI::TNetwork::TNodeWalker>(root, tRoot);

	try {
		getTRef()->walk(
			tRoot,
			convert<STI::Network::HubTrace, STI::TNetwork::TDeviceHubTrace>(trace)
		);	//remote call

		success = true;
	}
	catch (CORBA::TRANSIENT&) {
	}
	catch (CORBA::SystemException&) {
	}
	catch (CORBA::Exception&)
	{
	}

	//convert out values
	if (success) {
		convert<STI::TNetwork::TNodeWalker, STI::Network::DeviceHub::HubNodeWalker>(tRoot, root);
	}
}

