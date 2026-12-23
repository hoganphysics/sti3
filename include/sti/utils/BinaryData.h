#ifndef STI_UTILS_BINARYDATA_H
#define STI_UTILS_BINARYDATA_H

#include <algorithm>
#include <functional>
#include <type_traits>
#include <stdexcept>
#include <typeinfo>
#include <vector>
#include <memory>


namespace STI
{
namespace Utils
{

class BinaryData;
class BinaryDataStream;
class BinaryDataStreamTarget;


class BinaryData
{
public:

    template<typename T>
    BinaryData(T*& data, size_t length);

    BinaryData();
    ~BinaryData();
    
    BinaryData(const BinaryData&) = delete;
    void operator=(const BinaryData&) = delete;

    bool operator==(const BinaryData& other) const;
	bool operator!=(const BinaryData& other) const;

    void clear();

    size_t length() const;
    size_t bytes() const;
    size_t wordsize() const;

    bool hasLocalData() const;
    bool hasStream() const;
    bool isMaterialized() const;

    template<typename T>
    bool isType() const;

    template<typename T>
    bool get(T*& data, bool orphan);    //release if orphan=true
    
    template<typename T>
    bool get(T*& data) const;

    bool getBytes(char*& data) const;
    bool getBytes(char*& data, bool orphan);    //release if orphan=true

    template<typename T>
    void assign(T*& data, size_t length, bool takeOwnership=true);

    template<typename T>
    T* allocate(size_t length);

    void split(std::vector<std::shared_ptr<BinaryData>>& chunks, size_t maxBytes) const;
    void merge(std::vector<std::shared_ptr<BinaryData>>& chunks);

    void swap(BinaryData& other);

    void setMetadata(size_t length, size_t wordsize);
    void attachStream(const std::shared_ptr<BinaryDataStream>& stream);
    void attachStream(const std::shared_ptr<BinaryDataStream>& stream,
                      size_t length,
                      size_t wordsize);
    std::shared_ptr<BinaryDataStream> getStream() const;
    void retainStream(const std::shared_ptr<BinaryDataStream>& stream);

    bool materialize();

    // Materialize any stream and copy the local elements with their original type.
    std::shared_ptr<BinaryData> clone() const;
    bool transferTo(const std::shared_ptr<BinaryDataStreamTarget>& target);

	template<class Archive>
	void save(Archive& archive) const;

    template<class Archive>
    void load(Archive& archive);
    
private:  

    bool isOwner;
    size_t length_;
    size_t wordSize_;
    void* data_;

    std::vector<std::shared_ptr<BinaryDataStream>> streams;
    std::vector<std::shared_ptr<BinaryDataStream>> retainedStreams;

    std::function<void(void)> clearer;
    std::function<const std::type_info&(void)> getType;
    void (*copyElements)(BinaryData&, const void*, size_t) = nullptr;
};


} //Utils
} //STI



template<typename T>
STI::Utils::BinaryData::BinaryData(T*& data, size_t length)
: BinaryData()
{
    assign(data, length);
}

template<typename T>
bool STI::Utils::BinaryData::isType() const
{
    return getType && typeid(T) == getType();
}

template<typename T>
bool STI::Utils::BinaryData::get(T*& data, bool orphan)
{
    if (get(data)) {
        if (orphan) {
            isOwner = false;
        }
        return true;
    }
    return false;
}

template<typename T>
bool STI::Utils::BinaryData::get(T*& data) const
{
    if (getType && getType() == typeid(data)) {
        data = static_cast<T*>(data_);
        return (data != 0);
    }
    return false;
}

template<typename T>
void STI::Utils::BinaryData::assign(T*& data, size_t length, bool takeOwnership)
{
    clear();

    isOwner = takeOwnership;
    data_ = static_cast<void*>(data);
    wordSize_ = sizeof(T);
    length_ = length;

    if (length > 0) {
        clearer = [data]()
        {
            T* tData = data;
            delete [] tData;
        };            
    }
    else {
        clearer = [data]()
        {
            T* tData = data;
            delete tData;
        }; 
    }

    // Preserve the allocation type even when the logical word size differs
    // from sizeof(T), as it can for materialized byte streams.
    if constexpr (std::is_default_constructible_v<T> && std::is_copy_assignable_v<T>) {
        copyElements = [](BinaryData& target, const void* source, size_t bytes) {
            if (bytes % sizeof(T)) throw std::runtime_error("Incomplete binary element");
            const auto count = bytes / sizeof(T);
            auto* dest = target.allocate<T>(std::max<size_t>(1, count));
            std::copy_n(static_cast<const T*>(source), count, dest);
        };
    }

    getType = [data]() -> const std::type_info&
    {
        return typeid(data);
    };
}

template<typename T>
T* STI::Utils::BinaryData::allocate(size_t length)
{
    clear();
    T* tData = new T[length];
    assign(tData, length);
    return tData;
}


#endif
