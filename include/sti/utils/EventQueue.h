#ifndef STI_UTILS_EVENTQUEUE_H
#define STI_UTILS_EVENTQUEUE_H

#include <memory>
#include <condition_variable>
#include <mutex>
#include <thread>
#include <deque>

namespace STI
{
namespace Utils
{


template<class Event>
class EventQueue
{
public:
	EventQueue();
	virtual ~EventQueue();

	//Adds event to the back of the event queue (FIFO behavior)
	bool addEvent(const Event& evt);

	//Adds event to the front of the event queue (for high priority events)
	void addPriorityEvent(const Event& evt);

	void clearEvents();

	void start();
	void stop();

protected:
	template<class Launch>
	void startWith(Launch launch)
	{
		std::lock_guard lock(fifoMutex);
		if (running) return;

		// The worker must acquire fifoMutex before it can observe running.
		// If thread construction throws, the queue stays closed and retryable.
		eventThread = launch([this] { eventHandlerLoop(); });
		running = true;
	}

	// Transfer pending work to the caller before joining an in-flight handler.
	std::deque<Event> closeAndTakePending()
	{
		std::lock_guard lock(fifoMutex);
		running = false;
		condition.notify_all();
		std::deque<Event> pending;
		pending.swap(fifo);
		return pending;
	}

private:

	//Interface
	virtual void handleEvent(const Event& evt) = 0;
	virtual bool readyToHandleEvent(const Event& evt) { return true; }

	void eventHandlerLoop();

	std::deque<Event> fifo;
	std::thread eventThread;
	bool running;

	mutable std::mutex fifoMutex;
	mutable std::condition_variable condition;
};


} // UTILS
} // STI


//Implementation

template<class Event>
STI::Utils::EventQueue<Event>::EventQueue() : running(false)
{
}

template<class Event>
STI::Utils::EventQueue<Event>::~EventQueue() 
{
	stop();
}

template<class Event>
bool STI::Utils::EventQueue<Event>::addEvent(const Event& evt)
{
	std::unique_lock<std::mutex> writeLock(fifoMutex);
	if (running) {
		fifo.push_back(evt);
		condition.notify_all();
		return true;
	}
	return false;
}

template<class Event>
void STI::Utils::EventQueue<Event>::addPriorityEvent(const Event& evt)
{
	std::unique_lock<std::mutex> writeLock(fifoMutex);
	if (running) {
		fifo.push_front(evt);
		condition.notify_all();
	}
}

template<class Event>
void STI::Utils::EventQueue<Event>::clearEvents()
{
	std::unique_lock<std::mutex> writeLock(fifoMutex);
	fifo.clear();
	condition.notify_all();
}

template<class Event>
void STI::Utils::EventQueue<Event>::start()
{
	startWith([](auto run) { return std::thread(run); });
}

template<class Event>
void STI::Utils::EventQueue<Event>::stop()
{
	std::thread worker;
	{
		std::lock_guard lock(fifoMutex);
		running = false;
		condition.notify_all();
		worker = std::move(eventThread);
	}

	if (worker.joinable()) {
		worker.join();
	}
}

template<class Event>
void STI::Utils::EventQueue<Event>::eventHandlerLoop()
{
	for (;;) {
		Event eventToHandle;
		{
			std::unique_lock lock(fifoMutex);
			condition.wait(lock, [this] {
				return !running || (!fifo.empty() && readyToHandleEvent(fifo.front()));
			});
			if (!running) return;
			eventToHandle = fifo.front();
			fifo.pop_front();
		}
		handleEvent(eventToHandle);
	}
}

#endif

