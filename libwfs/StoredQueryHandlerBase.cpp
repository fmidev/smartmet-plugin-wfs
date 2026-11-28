#include "StoredQueryHandlerBase.h"
#include "Config.h"
#include "PluginImpl.h"
#include "WfsCapabilities.h"
#include "WfsException.h"
#include <ctpp2/CDT.hpp>
#include <fmt/format.h>
#include <macgyver/Exception.h>
#include <macgyver/TypeName.h>
#include <newbase/NFmiPoint.h>
#include <spine/Convenience.h>
#include <algorithm>
#include <cmath>
#include <ctime>
#include <filesystem>
#include <iostream>
#include <sstream>
#include <utility>

namespace SmartMet::Spine
{
class Reactor;
}  // namespace SmartMet::Spine

namespace SmartMet
{
namespace Plugin
{
namespace WFS
{
StoredQueryHandlerBase::StoredQueryHandlerBase(SmartMet::Spine::Reactor* reactor,
                                               const StoredQueryConfig::Ptr& config,
                                               PluginImpl& plugin_impl,
                                               const std::optional<std::string>& template_file_name)
    : StoredQueryParamRegistry(config),
      SupportsExtraHandlerParams(config),
      reactor(reactor),
      config(config),
      plugin_impl(plugin_impl),
      template_file(template_file_name)
{
  try
  {
    const auto& return_types = config->get_return_type_names();
    hidden = config->get_optional_config_param<bool>("hidden", false);

    silence_param_init_warnings(plugin_impl
				.get_config()
				.get_optional_config_param<bool>("silence_init_warnings", false));

    if (not hidden)
    {
      for (const auto& tn : return_types)
      {
        plugin_impl.get_capabilities().register_feature_use(tn);
      }
    }
  }
  catch (...)
  {
    throw Fmi::Exception::Trace(BCP, "Operation failed!");
  }
}

StoredQueryHandlerBase::~StoredQueryHandlerBase() = default;

void StoredQueryHandlerBase::perform_init()
{
  try
  {
    execute_init_actions();
    init_handler();
  } catch (...) {
    throw Fmi::Exception::Trace(BCP, "Operation failed!");
  }
}

void StoredQueryHandlerBase::init_handler() {}

std::string StoredQueryHandlerBase::get_query_name() const
{
  try
  {
    return config->get_query_id();
  }
  catch (...)
  {
    throw Fmi::Exception::Trace(BCP, "Operation failed!");
  }
}

std::string StoredQueryHandlerBase::get_title(const std::string& language) const
{
  try
  {
    return config->get_title(language);
  }
  catch (...)
  {
    throw Fmi::Exception::Trace(BCP, "Operation failed!");
  }
}

std::vector<std::string> StoredQueryHandlerBase::get_return_types() const
{
  try
  {
    return config->get_return_type_names();
  }
  catch (...)
  {
    throw Fmi::Exception::Trace(BCP, "Operation failed!");
  }
}

std::shared_ptr<RequestParameterMap> StoredQueryHandlerBase::process_params(
    const std::string& stored_query_id, std::shared_ptr<RequestParameterMap> orig_params) const
{
  try
  {
    const int debug_level = get_config()->get_debug_level();

    if (debug_level > 1)
    {
      std::cout << SmartMet::Spine::log_time_str() << ' ' << METHOD_NAME
                << ": ORIG_PARAMS=" << *orig_params << std::endl;
    }

    std::shared_ptr<RequestParameterMap> result =
        StoredQueryParamRegistry::resolve_handler_parameters(*orig_params, this);
    result->add("storedquery_id", stored_query_id);

    if (debug_level > 1)
    {
      std::cout << SmartMet::Spine::log_time_str() << ' ' << METHOD_NAME
                << ": PROCESSED_PARAMS=" << *result << std::endl;
    }

    return result;
  }
  catch (...)
  {
    throw Fmi::Exception::Trace(BCP, "Operation failed!");
  }
}

bool StoredQueryHandlerBase::redirect(const StoredQuery& query,
                                      std::string& new_stored_query_id) const
{
  try
  {
    (void)query;
    (void)new_stored_query_id;
    return false;
  }
  catch (...)
  {
    throw Fmi::Exception::Trace(BCP, "Operation failed!");
  }
}

std::string StoredQueryHandlerBase::get_cache_key_qualifier(const RequestParameterMap& params) const
{
  (void)params;

  // No data version known: the cached response is used at most for expiresSeconds, the time
  // the Expires header of the response promises, so that it cannot outlive new data for long
  const int seconds = (config ? config->get_expires_seconds() : 0);
  if (seconds <= 0)
    return {};
  return "t" + std::to_string(std::time(nullptr) / seconds);
}

const StoredQueryMap& StoredQueryHandlerBase::get_stored_query_map() const
{
  try
  {
    return plugin_impl.get_stored_query_map();
  }
  catch (...)
  {
    throw Fmi::Exception::Trace(BCP, "Operation failed!");
  }
}

std::shared_ptr<Fmi::TemplateFormatter> StoredQueryHandlerBase::get_formatter(
    bool debug_format) const
{
  try
  {
    if (debug_format)
    {
      return plugin_impl.get_ctpp_dump_formatter();
    }

    if (!template_file)
      throw Fmi::Exception(BCP, "Template formatter not set for stored query!");
    return plugin_impl.get_stored_query_formatter(*template_file);
  }
  catch (...)
  {
    throw Fmi::Exception::Trace(BCP, "Operation failed!");
  }
}

void StoredQueryHandlerBase::format_output(CTPP::CDT& hash,
                                           std::ostream& output,
                                           bool debug_format) const
{
  try
  {
    // std::cout << "HASH=\n" << hash.Dump(0, false, true) << std::endl;

    std::ostringstream formatter_log;
    auto formatter = get_formatter(debug_format);
    try
    {
      formatter->process(hash, output, formatter_log);
    }
    catch (...)
    {
      Fmi::Exception exception(BCP, "Template formatter exception", nullptr);
      exception.addDetail(formatter_log.str());
      exception.addParameter(WFS_EXCEPTION_CODE, WFS_OPERATION_PROCESSING_FAILED);
      throw exception;
    }
  }
  catch (...)
  {
    throw Fmi::Exception::Trace(BCP, "Operation failed!");
  }
}

std::pair<std::string, std::string> StoredQueryHandlerBase::get_2D_coord(
    const std::shared_ptr<SmartMet::Spine::CRSRegistry::Transformation>& transformation,
    double X,
    double Y)
{
  try
  {
    NFmiPoint p1(X, Y);
    NFmiPoint p2 = transformation->transform(p1);
    double w1 = std::max(std::fabs(p2.X()), std::fabs(p2.Y()));
    int prec = w1 < 1000 ? 5 : std::max(0, 7 - static_cast<int>(std::floor(log10(w1))));
    auto str_x = fmt::format("{:.{}f}", p2.X(), prec);
    auto str_y = fmt::format("{:.{}f}", p2.Y(), prec);
    return {str_x, str_y};
  }
  catch (...)
  {
    throw Fmi::Exception::Trace(BCP, "Operation failed!");
  }
}

void StoredQueryHandlerBase::set_2D_coord(
    const std::shared_ptr<SmartMet::Spine::CRSRegistry::Transformation>& transformation,
    double sx,
    double sy,
    CTPP::CDT& hash)
{
  try
  {
    auto xy = get_2D_coord(transformation, sx, sy);
    hash["x"] = xy.first;
    hash["y"] = xy.second;
  }
  catch (...)
  {
    throw Fmi::Exception::Trace(BCP, "Operation failed!");
  }
}  // namespace WFS

void StoredQueryHandlerBase::set_2D_coord(
    std::shared_ptr<SmartMet::Spine::CRSRegistry::Transformation> transformation,
    const std::string& sx,
    const std::string& sy,
    CTPP::CDT& hash)
{
  try
  {
    set_2D_coord(transformation, std::stod(sx), std::stod(sy), hash);
  }
  catch (...)
  {
    throw Fmi::Exception::Trace(BCP, "Operation failed!");
  }
}

const std::string& StoredQueryHandlerBase::get_data_source() const
{
  return get_plugin_impl().get_data_source();
}
bool StoredQueryHandlerBase::is_gridengine_disabled() const
{
  return get_plugin_impl().is_gridengine_disabled();
}

std::map<std::string, HandlerFactorySummary::ParamInfo>
StoredQueryHandlerBase::get_param_info() const
{
    return StoredQueryParamRegistry::get_param_info();
}

}  // namespace WFS
}  // namespace Plugin
}  // namespace SmartMet
