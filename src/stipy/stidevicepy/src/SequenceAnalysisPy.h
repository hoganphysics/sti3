#ifndef STI_PYTHON_SEQUENCEANALYSISPY_H
#define STI_PYTHON_SEQUENCEANALYSISPY_H

#include <sti/engine/SequenceAnalysis.h>
#include <pybind11/pybind11.h>
#include <pybind11/stl.h>
#include <cmath>

namespace STI::Python
{
namespace py = pybind11;
using STI::Engine::AnalysisValue;

inline AnalysisValue analysisValue(py::handle object, unsigned depth = 0)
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
            map.emplace(key.cast<std::string>(), analysisValue(value, depth + 1));
        }
        return {std::move(map)};
    }
    if (py::isinstance<py::list>(object)) {
        AnalysisValue::List list;
        for (auto item : object) list.push_back(analysisValue(item, depth + 1));
        return {std::move(list)};
    }
    throw py::type_error("Unsupported sequence option");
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

template<class T>
void declareSequenceAnalysis(T& self, const STI::Engine::PostProcessTarget& target,
                             py::object options, std::optional<std::string> key)
{
    STI::Engine::SequenceAnalysis request{target, {}, key};
    if (!options.is_none()) {
        if (!py::isinstance<py::dict>(options)) throw py::type_error("Expected a dictionary of options");
        request.options = std::get<AnalysisValue::Map>(analysisValue(options).value);
    }
    self.postProcessSequence(request);
}
}

#endif
