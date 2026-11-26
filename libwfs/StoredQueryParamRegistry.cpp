#include "StoredQueryParamRegistry.h"
#include "ArrayParameterTemplate.h"
#include "HandlerFactorySummary.h"
#include "ScalarParameterTemplate.h"
#include "WfsException.h"
#include <boost/bind/bind.hpp>
#include <macgyver/DateTime.h>
#include <macgyver/DistanceParser.h>
#include <macgyver/Exception.h>
#include <macgyver/StringConversion.h>
#include <macgyver/TypeName.h>
#include <spine/Value.h>
#include <algorithm>
#include <iterator>
#include <optional>
#include <sstream>
#include <utility>
#include <vector>

namespace bw = SmartMet::Plugin::WFS;
namespace ph = boost::placeholders;

using bw::StoredQueryParamRegistry;
using SmartMet::Spine::Value;

namespace
{
enum TypeInd
{
  P_INT = 1,
  P_UINT,
  P_DOUBLE,
  P_STRING,
  P_TIME,
  P_POINT,
  P_BBOX,
  P_BOOL
};

// Add the value of a scalar parameter of type 'type_ind'
void add_scalar_value(bw::RequestParameterMap& result,
                      const std::string& name,
                      int type_ind,
                      const Value& value)
{
  switch (type_ind)
  {
    case P_INT:
      result.add(name, value.get_int());
      break;

    case P_UINT:
      result.add(name, value.get_uint());
      break;

    case P_DOUBLE:
    {
      if (Fmi::ascii_tolower_copy(name) == "maxdistance")
      {
        try
        {
          result.add(name, value.get_double());
        }
        catch (...)
        {
          std::string maxdistance = value.get_string();
          result.add(name, Fmi::DistanceParser::parse_meter(maxdistance));
        }
      }
      else
      {
        result.add(name, value.get_double());
      }
    }
      break;

    case P_STRING:
      result.add(name, value.get_string());
      break;

    case P_TIME:
      result.add(name, value.get_ptime(true));
      break;

    case P_POINT:
      result.add(name, value.get_point());
      break;

    case P_BBOX:
      result.add(name, value.get_bbox());
      break;

    case P_BOOL:
      result.add(name, value.get_bool());
      break;

    default:
      // Not supposed to happen
      throw Fmi::Exception(BCP,
                                       "INTERNAL ERROR at line " + Fmi::to_string(__LINE__));
  }
}

// Check the number of the values of an array parameter
void check_value_count(const std::string& name,
                       std::size_t n_values,
                       std::size_t min_size,
                       std::size_t max_size,
                       std::size_t step)
{
  if (n_values < min_size or n_values > max_size)
  {
    std::ostringstream msg;
    msg << "Number of the values '" << n_values << "' for the parameter '" << name
        << "' is out of the range [" << min_size << ".." << max_size << "]!";
    throw Fmi::Exception(BCP, msg.str());
  }
  if (step > 1 and ((n_values - min_size) % step != 0))
  {
    int cnt = 1 + (max_size - min_size) / step;
    std::ostringstream msg;
    msg << "Number of the values '" << n_values << "' for the parameter '" << name
        << "' is invalid!";
    switch (cnt)
    {
      case 1:
        msg << " (" << min_size << " values expected)";
        break;

      case 2:
      case 3:
      case 4:
      case 5:
        msg << " (";
        for (int i = 0; i < cnt; i++)
        {
          if (i > 0)
            msg << (i == cnt - 1 ? " or " : ", ");
          msg << min_size + i * step;
        }
        msg << " values expected)";
        break;

      default:
        msg << " (" << min_size << ", " << min_size + step << ",... , "
            << min_size + (cnt - 1) * step << " values expected)";
        break;
    }

    throw Fmi::Exception(BCP, msg.str());
  }
}

// Add a value of an array parameter of type 'type_ind'
void add_array_value(bw::RequestParameterMap& result,
                     const std::string& name,
                     int type_ind,
                     const Value& value)
{
  switch (type_ind)
  {
    case P_INT:
      result.add(name, value.get_int());
      break;

    case P_UINT:
      result.add(name, value.get_uint());
      break;

    case P_DOUBLE:
      result.add(name, value.get_double());
      break;

    case P_STRING:
      result.add(name, value.get_string());
      break;

    case P_TIME:
      result.add(name, value.get_ptime(true));
      break;

    default:
      // Not supposed to happen
      throw Fmi::Exception(
          BCP, "INTERNAL ERROR at line " + Fmi::to_string(__LINE__));
  }
}
}  // namespace

StoredQueryParamRegistry::StoredQueryParamRegistry(StoredQueryConfig::Ptr config)
    : bw::StoredQueryConfig::Wrapper(std::move(config))
{
  try
  {
    supported_type_names[typeid(int64_t).name()] = P_INT;
    supported_type_names[typeid(uint64_t).name()] = P_UINT;
    supported_type_names[typeid(double).name()] = P_DOUBLE;
    supported_type_names[typeid(std::string).name()] = P_STRING;
    supported_type_names[typeid(Fmi::DateTime).name()] = P_TIME;
    supported_type_names[typeid(SmartMet::Spine::Point).name()] = P_POINT;
    supported_type_names[typeid(SmartMet::Spine::BoundingBox).name()] = P_BBOX;
    supported_type_names[typeid(bool).name()] = P_BOOL;
  }
  catch (...)
  {
    throw Fmi::Exception::Trace(BCP, "Operation failed!");
  }
}

StoredQueryParamRegistry::~StoredQueryParamRegistry() = default;
StoredQueryParamRegistry::ParamRecBase::~ParamRecBase() = default;
StoredQueryParamRegistry::ScalarParameterRec::~ScalarParameterRec() = default;
StoredQueryParamRegistry::ArrayParameterRec::~ArrayParameterRec() = default;


std::shared_ptr<bw::RequestParameterMap> StoredQueryParamRegistry::resolve_handler_parameters(
    const bw::RequestParameterMap& src, const SupportsExtraHandlerParams* extra_params) const
{
  try
  {
    bool case_sensitive_params = get_config()->use_case_sensitive_params();
    std::shared_ptr<bw::RequestParameterMap> result(
	new bw::RequestParameterMap(case_sensitive_params));

    for (const auto& map_item : param_map)
    {
      const std::string& name = map_item.first;
      auto& item_ref = *map_item.second;
      int type_ind = supported_type_names.at(item_ref.type_name);
      if (typeid(item_ref) == typeid(ScalarParameterRec))
      {
        const ScalarParameterRec& rec = dynamic_cast<ScalarParameterRec&>(item_ref);

        SmartMet::Spine::Value value;
        if (rec.required)
        {
          value = rec.param_def->get_value(src, extra_params);
        }
        else if (not rec.param_def->get_value(value, src, extra_params))
        {
          // Optional scalar parameter omitted.
          continue;
        }

        add_scalar_value(*result, name, type_ind, value);
      }
      else if (typeid(item_ref) == typeid(ArrayParameterRec))
      {
        const ArrayParameterRec& rec = dynamic_cast<ArrayParameterRec&>(item_ref);

        std::vector<SmartMet::Spine::Value> values = rec.param_def->get_value(src, extra_params);
        check_value_count(name, values.size(), rec.min_size, rec.max_size, rec.step);

        for (const SmartMet::Spine::Value& value : values)
        {
          add_array_value(*result, name, type_ind, value);
        }
      }
      else
      {
        // Not supposed to happen
        throw Fmi::Exception(BCP, "INTERNAL ERROR at line " + Fmi::to_string(__LINE__));
      }
    }

    return result;
  }
  catch (...)
  {
    throw Fmi::Exception::Trace(BCP, "Operation failed!");
  }
}

namespace
{
// Whether a value taken from the request could have been given by the template item
bool item_allows(const bw::ParameterTemplateItem& item,
                 const Value& value,
                 const bw::StoredQueryConfig& config)
{
  if (!item.param_ref)
    return item.absent;  // Not configured: nothing to compare with

  const auto* desc = config.get_param_desc(*item.param_ref);
  if (desc == nullptr)
    return true;  // A named parameter of the configuration, not a request parameter

  try
  {
    desc->param_def.convValue(value).check_limits(desc->lower_limit, desc->upper_limit);
    return true;
  }
  catch (...)
  {
    return false;
  }
}

[[noreturn]] void throw_bad_handler_parameter(const std::string& name, const std::string& reason)
{
  Fmi::Exception exception(BCP, "Invalid value of the parameter '" + name + "': " + reason);
  exception.addParameter(WFS_EXCEPTION_CODE, WFS_INVALID_PARAMETER_VALUE);
  throw exception.disableStackTrace();
}
}  // namespace

void StoredQueryParamRegistry::check_handler_parameters(
    const bw::RequestParameterMap& params, const SupportsExtraHandlerParams* extra_params) const
{
  try
  {
    const auto& config = *get_config();
    const bool case_sensitive = config.use_case_sensitive_params();
    const bw::RequestParameterMap no_request(case_sensitive);

    for (const auto& map_item : param_map)
    {
      const std::string& name = map_item.first;
      const auto& item_ref = *map_item.second;
      const int type_ind = supported_type_names.at(item_ref.type_name);
      const std::vector<Value> values = params.get_values(name);

      // The handlers leave parameters out of the feature IDs they create, for example the
      // location parameters when the ID is for a single station
      if (values.empty())
        continue;

      if (typeid(item_ref) == typeid(ScalarParameterRec))
      {
        const auto& rec = dynamic_cast<const ScalarParameterRec&>(item_ref);
        const auto& item = rec.param_def->get_item();
        if (values.size() > 1)
          throw_bad_handler_parameter(name, "a single value expected");

        if (item.plain_text)
        {
          // A value given by the configuration alone must be the configured one. Times are
          // not compared, since they may be relative to the current time. The handlers may
          // narrow a count down (but not to zero), for example to one station in the ID of a
          // station.
          if (type_ind == P_TIME)
            continue;

          bw::RequestParameterMap expected(case_sensitive);
          add_scalar_value(
              expected, name, type_ind, rec.param_def->get_value(no_request, extra_params));
          bw::RequestParameterMap actual(case_sensitive);
          try
          {
            add_scalar_value(actual, name, type_ind, values.front());
          }
          catch (...)
          {
            throw_bad_handler_parameter(name, "the value is of a wrong type");
          }

          const Value configured = expected.get_values(name).at(0);
          const Value given = actual.get_values(name).at(0);
          const bool narrowed = (type_ind == P_UINT && given.get_uint() >= 1 &&
                                 given.get_uint() <= configured.get_uint());
          if (!(given == configured) && !narrowed)
            throw_bad_handler_parameter(name, "the value differs from the configured one");
        }
        else if (!item_allows(item, values.front(), config))
        {
          throw_bad_handler_parameter(
              name,
              "the value '" + values.front().to_string() +
                  "' is not allowed by the stored query parameter");
        }
      }
      else
      {
        const auto& rec = dynamic_cast<const ArrayParameterRec&>(item_ref);
        check_value_count(name, values.size(), rec.min_size, rec.max_size, rec.step);

        // Values from the request must be within the limits of the stored query parameters.
        // Arrays given by the configuration alone are replaced by the handlers, for example
        // with the station found, so only their sizes are checked.
        const auto& items = rec.param_def->get_items();
        const bool from_request = std::any_of(items.begin(),
                                              items.end(),
                                              [](const ParameterTemplateItem& item)
                                              { return !!item.param_ref; });
        if (!from_request)
          continue;

        for (const Value& value : values)
        {
          const bool allowed = std::any_of(
              items.begin(),
              items.end(),
              [&](const ParameterTemplateItem& item)
              {
                if (item.plain_text)
                  return value.to_string() == item.plain_text->to_string();
                return item_allows(item, value, config);
              });
          if (!allowed)
            throw_bad_handler_parameter(name,
                                        "the value '" + value.to_string() +
                                            "' is not allowed by the stored query parameters");
        }
      }
    }
  }
  catch (...)
  {
    throw Fmi::Exception::Trace(BCP, "Operation failed!");
  }
}

std::set<std::string> StoredQueryParamRegistry::get_param_names() const
{
  try
  {
    std::set<std::string> result;
    std::transform(
        param_map.begin(),
        param_map.end(),
        std::inserter(result, result.begin()),
        boost::bind(&std::pair<const std::string, std::shared_ptr<ParamRecBase> >::first, ph::_1));
    return result;
  }
  catch (...)
  {
    throw Fmi::Exception::Trace(BCP, "Operation failed!");
  }
}

std::map<std::string, bw::HandlerFactorySummary::ParamInfo>
StoredQueryParamRegistry::get_param_info() const
{
    // Explicit specifications of readable type names. For others C++ type name demangling is being used
    static std::map<std::string, std::string> name_remap =
        {
            { typeid(std::string).name(), "string" }
            , { typeid(Fmi::DateTime).name(), "posix_time" }
            , { typeid(SmartMet::Spine::BoundingBox).name(), "bounding_box" }
        };

    std::map<std::string, HandlerFactorySummary::ParamInfo> result;
    for (const auto& map_item : param_map) {
        const ParamRecBase* p1 = map_item.second.get();
        auto iter = name_remap.find(p1->type_name);
        HandlerFactorySummary::ParamInfo p_info;
        p_info.name = map_item.first;
        p_info.type = iter == name_remap.end()
            ? Fmi::demangle_cpp_type_name(p1->type_name)
            : iter->second;
        p_info.description = p1->description;
        p_info.mandatory = false;

        const auto* p_scalar = dynamic_cast<const ScalarParameterRec*>(p1);
        if (p_scalar) {
            p_info.mandatory = p_scalar->required;
        } else {
            const auto* p_array = dynamic_cast<const ArrayParameterRec*>(p1);
            if (p_array) {
                HandlerFactorySummary::SizeInfo size_info{};
                size_info.min_size = p_array->min_size;
                size_info.max_size = p_array->max_size;
                size_info.step = p_array->step;
                p_info.size_info = size_info;
            } else {
                // Should never happen: simply skip it
                continue;
            }
        }

        result[p1->name] = p_info;
    }
    return result;
}

void StoredQueryParamRegistry::register_scalar_param(
    const std::string& name,
    const std::string& description,
    std::shared_ptr<ScalarParameterTemplate> param_def,
    bool required)
{
  try
  {
    std::shared_ptr<ScalarParameterRec> rec(new ScalarParameterRec);
    rec->name = name;
    rec->description = description;
    rec->param_def = std::move(param_def);
    rec->type_name = typeid(std::string).name();
    rec->required = required;
    add_param_rec(rec);
  }
  catch (...)
  {
    throw Fmi::Exception::Trace(BCP, "Operation failed!");
  }
}

/* Full scope here only to satisfy Doxygen */
void SmartMet::Plugin::WFS::StoredQueryParamRegistry::register_array_param(
    const std::string& name,
    const std::string& description,
    std::shared_ptr<ArrayParameterTemplate> param_def,
    std::size_t min_size,
    std::size_t max_size,
    std::size_t step)
{
  try
  {
    std::shared_ptr<ArrayParameterRec> rec(new ArrayParameterRec);
    rec->name = name;
    rec->description = description;
    rec->param_def = std::move(param_def);
    rec->type_name = typeid(std::string).name();
    rec->min_size = min_size;
    rec->max_size = max_size;
    rec->step = step;
    add_param_rec(rec);
  }
  catch (...)
  {
    throw Fmi::Exception::Trace(BCP, "Operation failed!");
  }
}

void StoredQueryParamRegistry::add_param_rec(const std::shared_ptr<ParamRecBase>& rec)
{
  try
  {
    using Fmi::demangle_cpp_type_name;

    // Verify that template argument value is supported
    const std::string& type_name = rec->type_name;
    if (supported_type_names.count(type_name) == 0)
    {
      std::string sep;
      std::ostringstream msg;
      std::ostringstream msg2;
      msg << "Not supported type '" << demangle_cpp_type_name(type_name) << "' "
          << "['" << type_name << "']";

      msg2 << "Use one of ";
      for (const auto& map_item : supported_type_names)
      {
        msg2 << sep << '\'' << demangle_cpp_type_name(map_item.first) << '\'';
        sep = ", ";
      }
      Fmi::Exception exception(BCP, msg.str());
      exception.addDetail(msg2.str());
      throw exception;
    }

    const std::string& name = rec->name;
    if (not param_map.insert(std::make_pair(name, rec)).second)
    {
      throw Fmi::Exception(BCP, "Duplicate parameter name '" + name + "'!");
    }
  }
  catch (...)
  {
    throw Fmi::Exception::Trace(BCP, "Operation failed!");
  }
}
