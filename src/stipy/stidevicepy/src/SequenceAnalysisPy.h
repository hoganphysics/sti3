#ifndef STI_PYTHON_SEQUENCEANALYSISPY_H
#define STI_PYTHON_SEQUENCEANALYSISPY_H

#include "MixedValuePy.h"
#include <sti/utils/MetaData.h>
#include <sti/engine/SequenceAnalysis.h>
#include <pybind11/pybind11.h>
#include <pybind11/stl.h>
#include <cmath>

namespace STI::Python
{
namespace py = pybind11;
using STI::Engine::AnalysisValue;

inline AnalysisValue analysisValue(py::handle object, unsigned depth = 0, bool shot = false)
{
    if (depth > 64) throw py::value_error("Sequence options nested too deeply");
    if (object.is_none()) return {};
    if (py::isinstance<py::bool_>(object)) return {object.cast<bool>()};
    if (py::isinstance<py::int_>(object)) return {object.cast<std::int64_t>()};
    if (py::isinstance<py::float_>(object)) {
        auto value = object.cast<double>();
        if (!std::isfinite(value)) throw py::value_error("Sequence options must be finite");
        return {value};
    }
    if (py::isinstance<py::str>(object)) return {object.cast<std::string>()};
    if (py::isinstance<py::dict>(object)) {
        AnalysisValue::Map map;
        for (auto [key, value] : py::reinterpret_borrow<py::dict>(object)) {
            if (!py::isinstance<py::str>(key)) throw py::type_error("Expected string option key");
            map.emplace(key.cast<std::string>(), analysisValue(value, depth + 1, shot));
        }
        return {std::move(map)};
    }
    if (py::isinstance<py::list>(object) || (shot && py::isinstance<py::tuple>(object))) {
        AnalysisValue::List list;
        for (auto item : object) list.push_back(analysisValue(item, depth + 1, shot));
        return {std::move(list)};
    }
    throw py::type_error("Unsupported sequence option");
}

inline std::shared_ptr<const AnalysisValue::Map> shotOptions(py::handle options)
{
    if (!py::isinstance<py::dict>(options)) return {};
    auto typed = std::make_shared<AnalysisValue::Map>();
    for (auto [key, value] : py::reinterpret_borrow<py::dict>(options)) {
        if (!py::isinstance<py::str>(key)) continue;
        try {
            typed->emplace(key.cast<std::string>(), analysisValue(value, 1, true));
        } catch (const py::builtin_exception&) {
            // Keep the legacy MixedValue encoding for this field alone.
        }
    }
    return typed;
}

inline py::object pythonValue(const AnalysisValue& option)
{
    return std::visit([](const auto& value) -> py::object {
        using T = std::decay_t<decltype(value)>;
        if constexpr (std::is_same_v<T, std::monostate>) return py::none();
        else if constexpr (std::is_same_v<T, AnalysisValue::Map>) {
            py::dict dict;
            for (const auto& [key, item] : value) dict[py::str(key)] = pythonValue(item);
            return dict;
        }
        else if constexpr (std::is_same_v<T, AnalysisValue::List>) {
            py::list list;
            for (const auto& item : value) list.append(pythonValue(item));
            return list;
        }
        else return py::cast(value);
    }, option.value);
}

inline py::object collectedValue(const STI::Utils::MixedValue& value)
{
    if (value.getType() != STI::Utils::MixedValueType::Vector)
        return STI::Python::MixedValuePy::convertValue(value);
    py::list items;
    for (const auto& item : value.getVector()) items.append(collectedValue(item));
    return items;
}

inline py::dict collectedData(const STI::Utils::MetaData& data)
{
    py::dict result;
    for (const auto& key : data.keys())
        result[py::str(key)] = collectedValue(data.getMetaData(key));
    return result;
}

// Reconstruct a fresh dictionary for each reader, retaining legacy fields
// that have no AnalysisValue representation.
inline py::dict pythonShotOptions(const STI::Utils::MetaData& data, const AnalysisValue::Map* typed)
{
    auto options = collectedData(data);
    if (typed)
        for (const auto& [key, value] : *typed)
            options[py::str(key)] = pythonValue(value);
    return options;
}

template<class T>
void declareSequenceAnalysis(T& self, const STI::Engine::PostProcessTarget& target,
                             py::object options, std::optional<std::string> key,
                             std::optional<STI::Engine::PostProcessTarget> collect,
                             std::optional<double> wait)
{
    if (wait && (!std::isfinite(*wait) || *wait < 0))
        throw py::value_error("wait must be finite and nonnegative");
    STI::Engine::SequenceAnalysis request{target, {}, key, collect, wait};
    if (!options.is_none()) {
        if (!py::isinstance<py::dict>(options)) throw py::type_error("Expected a dictionary of options");
        request.options = std::get<AnalysisValue::Map>(analysisValue(options).value);
    }
    self.postProcessSequence(request);
}
}

#endif
