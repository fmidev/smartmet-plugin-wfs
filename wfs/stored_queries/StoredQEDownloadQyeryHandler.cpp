#include "AreaUtils.h"
#include "FeatureID.h"
#include "PluginImpl.h"
#include "RequestParameterMap.h"
#include "RequiresGeoEngine.h"
#include "RequiresQEngine.h"
#include "StoredAtomQueryHandlerBase.h"
#include "StoredQueryConfig.h"
#include "StoredQueryHandlerFactories.h"
#include "StoredQueryHandlerFactoryDef.h"
#include "StoredQueryParamRegistry.h"
#include "SupportsBoundingBox.h"
#include "SupportsExtraHandlerParams.h"
#include "WfsException.h"
#include "stored_queries/StoredQEDownloadQueryHandler.h"
#include <boost/algorithm/string.hpp>
#include <boost/bind/bind.hpp>
#include <boost/format.hpp>
#include <boost/lambda/lambda.hpp>
#include <engines/gis/GdalUtils.h>
#include <engines/querydata/Engine.h>
#include <engines/querydata/MetaData.h>
#include <engines/querydata/MetaQueryOptions.h>
#include <engines/querydata/Q.h>
#include <macgyver/DateTime.h>
#include <macgyver/Exception.h>
#include <macgyver/StringConversion.h>
#include <macgyver/TypeName.h>
#include <newbase/NFmiArea.h>
#include <newbase/NFmiPoint.h>
#include <spine/CRSRegistry.h>
#include <spine/Convenience.h>
#include <spine/Value.h>
#include <algorithm>
#include <cpl_error.h>
#include <cstdint>
#include <iostream>
#include <iterator>
#include <list>
#include <memory>
#include <ogr_geometry.h>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <vector>

class NFmiRect;
namespace SmartMet::Plugin::WFS
{
class StoredQueryHandlerBase;
}  // namespace SmartMet::Plugin::WFS
namespace SmartMet::Spine
{
class Reactor;
}  // namespace SmartMet::Spine

namespace bw = SmartMet::Plugin::WFS;
namespace ba = boost::algorithm;
namespace bl = boost::lambda;
namespace ph = boost::placeholders;

using boost::format;
using boost::str;
using bw::StoredQEDownloadQueryHandler;
using SmartMet::Spine::CaseInsensitiveLess;
using SmartMet::Spine::str_iequal;

namespace qe = SmartMet::Engine::Querydata;

namespace
{
const char* P_PRODUCER = "producer";
const char* P_ORIGIN_TIME = "originTime";
const char* P_BEGIN = "beginTime";
const char* P_FULL_INTERVAL = "fullInterval";
const char* P_END = "endTime";
const char* P_PARAM = "meteoParam";
const char* P_LEVEL_TYPE = "levelType";
const char* P_LEVEL_VALUE = "levelValue";
const char* P_FORMAT = "format";
const char* P_PROJECTION = "projection";

const char* DATA_CRS_NAME = "urn:ogc:def:crs:EPSG::4326";

}  // namespace

class ToXYVisitor : public OGRDefaultGeometryVisitor
{
 public:
  ToXYVisitor(const NFmiArea& area) : m_area(area) {}

  void visit(OGRPoint* point) override
  {
    auto tmp = m_area.ToXY(NFmiPoint(point->getX(), point->getY()));
    point->setX(tmp.X());
    point->setY(tmp.Y());
  }

 private:
  const NFmiArea& m_area;
};

class ToLatLonVisitor : public OGRDefaultGeometryVisitor
{
 public:
  ToLatLonVisitor(const NFmiArea& area) : m_area(area) {}

  void visit(OGRPoint* point) override
  {
    auto tmp = m_area.ToLatLon(NFmiPoint(point->getX(), point->getY()));
    point->setX(tmp.X());
    point->setY(tmp.Y());
  }

 private:
  const NFmiArea& m_area;
};

StoredQEDownloadQueryHandler::StoredQEDownloadQueryHandler(
    SmartMet::Spine::Reactor* reactor,
    const StoredQueryConfig::Ptr& config,
    PluginImpl& plugin_data,
    const std::optional<std::string>& template_file_name)

    : StoredQueryParamRegistry(config),
      SupportsExtraHandlerParams(config, false),
      RequiresGeoEngine(reactor),
      RequiresQEngine(reactor),
      StoredAtomQueryHandlerBase(reactor, config, plugin_data, template_file_name),
      SupportsBoundingBox(config, plugin_data.get_crs_registry(), false),
      default_format("grib2"),
      debug_level(get_config()->get_debug_level())
{
  try
  {
    register_array_param<std::string>(P_PRODUCER,
        "An array of supported formats. The default value is \"grib2,grib1,netcdf\")."
        " The \"grib2\" format is supported even if it is not defined at the array.",
        0, 1);

    register_array_param<Fmi::DateTime>(
        P_ORIGIN_TIME,
        "",
        0,
        1);

    register_array_param<Fmi::DateTime>(
        P_BEGIN,
        "The start time of the requested time period (YYYY-MM-DDTHHMIZ).",
        0,
        1);

    register_array_param<Fmi::DateTime>(
        P_END,
        "The end time of the requested time period (YYYY-MM-DDTHHMIZ).",
        0,
        1);

    register_scalar_param<int64_t>(
        P_FULL_INTERVAL,
        "If non zero then the full specified time interval must be present in"
        " the model data for the model to be used. Otherwise the overlapping"
        " is sufficient.",
        false);

    register_array_param<std::string>(
        P_PARAM,
        "An array of fields whose values should be returned in the response."
        );

    register_array_param<std::string>(
        P_LEVEL_TYPE,
        "An array of level types used in the query.",
        0);

    register_array_param<double>(
        P_LEVEL_VALUE,
        "An array of the model levels that can be used in the query. An empty array"
        " means that all the levels can be used.",
        0);

    register_array_param<std::string>(
        P_FORMAT,
        "The format used in the response. The default value is \"grib2\".",
        0,
        1);

    register_array_param<std::string>(
        P_PROJECTION,
        "The coordinate projection used in the response.",
        0,
        1);

    std::vector<std::string> tmp1;
    if (config->get_config_array<std::string>("producers", tmp1))
    {
      std::copy(tmp1.begin(), tmp1.end(), std::inserter(producers, producers.begin()));
      if (debug_level > 0)
      {
        std::ostringstream msg;
        msg << SmartMet::Spine::log_time_str() << ": [WFS] [DEBUG] ["
            << get_config()->get_query_id() << "] Supported producers:";
        std::for_each(producers.begin(), producers.end(), bl::var(msg) << " '" << bl::_1 << "'");
        msg << '\n';
        std::cout << msg.str() << std::flush;
      }
    }

    // Support at least default format
    formats.insert(default_format);

    // Support configured or default formats.
    tmp1.clear();
    if (config->get_config_array<std::string>("formats", tmp1))
    {
      std::copy(tmp1.begin(), tmp1.end(), std::inserter(formats, formats.begin()));
    }
    else
    {
      // Set default formats
      std::string formatList[] = {"grib2", "grib1", "netcdf"};
      formats.insert(formatList, formatList + 3);
    }

    for (auto format : formats)
      Fmi::ascii_tolower(format);

    if (debug_level > 0)
    {
      std::ostringstream msg;
      msg << SmartMet::Spine::log_time_str() << ": [WFS] [DEBUG] [" << get_config()->get_query_id()
          << "] Supported formats:";
      std::for_each(formats.begin(), formats.end(), bl::var(msg) << " '" << bl::_1 << "'");
      msg << '\n';
      std::cout << msg.str() << std::flush;
    }
  }
  catch (...)
  {
    throw Fmi::Exception::Trace(BCP, "Operation failed!");
  }
}

StoredQEDownloadQueryHandler::~StoredQEDownloadQueryHandler() = default;

std::string StoredQEDownloadQueryHandler::get_handler_description() const
{
    return "Forecast data: download when data source is QEngine";
}

namespace
{
template <typename ValueType, typename DestType>
void handle_opt_param(const bw::RequestParameterMap& params,
                      const std::string& name,
                      DestType& dest,
                      void (DestType::*setter)(const ValueType&))
{
  try
  {
    if (params.count(name))
    {
      auto value = params.get_single<ValueType>(name);
      (dest.*setter)(value);
    }
  }
  catch (...)
  {
    throw Fmi::Exception::Trace(BCP, "Operation failed!");
  }
}

void dump_meta_query_options(const qe::MetaQueryOptions& opt)
{
  try
  {
    std::cout << "MetaQueryOptions:";
    if (opt.hasProducer())
      std::cout << " producer='" << opt.getProducer() << "'";

    if (opt.hasOriginTime())
      std::cout << " originTime='" << Fmi::date_time::to_simple_string(opt.getOriginTime()) << "'";

    if (opt.hasFirstTime())
      std::cout << " firstTime='" << Fmi::date_time::to_simple_string(opt.getFirstTime()) << "'";

    if (opt.hasLastTime())
      std::cout << " lastTime='" << Fmi::date_time::to_simple_string(opt.getLastTime()) << "'";

    if (opt.hasParameters())
    {
      std::cout << " parameters=[";
      for (const auto& param : opt.getParameters())
      {
        std::cout << "'" << param << "' ";
      }
      std::cout << "]";
    }

    if (opt.hasBoundingBox())
    {
      const auto bbox = opt.getBoundingBox();
      std::cout << " boundingBox=((" << bbox.ul << ") (" << bbox.ur << ") (" << bbox.br << ") ("
                << bbox.bl << "))";
    }

    if (opt.hasLevelTypes())
    {
      std::string sep;
      const auto level_types = opt.getLevelTypes();
      std::cout << " levelTypes=[";
      for (const auto& item : level_types)
      {
        std::cout << sep << "'" << item << "'";
        sep = " ";
      }
      std::cout << "]";
    }

    if (opt.hasLevelValues())
    {
      std::string sep;
      const auto level_values = opt.getLevelValues();
      std::cout << " levelValues=[";
      for (const auto& item : level_values)
      {
        std::cout << sep << item;
        sep = " ";
      }
      std::cout << "]";
    }
    std::cout << std::endl;
  }
  catch (...)
  {
    throw Fmi::Exception::Trace(BCP, "Operation failed!");
  }
}
}  // namespace

std::string StoredQEDownloadQueryHandler::get_cache_key_qualifier(
    const bw::RequestParameterMap& params) const
{
  try
  {
    // The response depends on the latest available model origin time(s), which
    // are not part of the request parameters unless the client explicitly asked
    // for a specific origin time. Fold the origin times of the models that would
    // be selected into the cache key, so that a cached response is invalidated
    // automatically as soon as a new model run becomes available.
    qe::MetaQueryOptions opt;
    handle_opt_param(params, P_PRODUCER, opt, &qe::MetaQueryOptions::setProducer);
    handle_opt_param(params, P_ORIGIN_TIME, opt, &qe::MetaQueryOptions::setOriginTime);

    std::set<std::string> origin_times;
    for (const auto& meta_info : q_engine->getEngineMetadata(opt))
    {
      if (not producers.empty() and producers.count(meta_info.producer) == 0)
        continue;
      origin_times.insert(meta_info.producer + ':' + Fmi::to_iso_string(meta_info.originTime));
    }

    return ba::join(origin_times, ",");
  }
  catch (...)
  {
    throw Fmi::Exception::Trace(BCP, "Operation failed!");
  }
}

namespace
{
// Add the model metadata
void add_model_info(bw::RequestParameterMap& pm, const qe::MetaData& meta_info)
{
  pm.add("_firstTime", meta_info.firstTime);
  pm.add("_lastTime", meta_info.lastTime);
  pm.add("_timeStep", meta_info.timeStep);
  pm.add("_nTimeSteps", meta_info.nTimeSteps);
  pm.add("_WKT", meta_info.WKT);
  pm.add("_ullon", meta_info.ullon);
  pm.add("_ullat", meta_info.ullat);
  pm.add("_urlon", meta_info.urlon);
  pm.add("_urlat", meta_info.urlat);
  pm.add("_bllon", meta_info.bllon);
  pm.add("_bllat", meta_info.bllat);
  pm.add("_brlon", meta_info.brlon);
  pm.add("_brlat", meta_info.brlat);
  pm.add("_xNumber", meta_info.xNumber);
  pm.add("_yNumber", meta_info.yNumber);
  pm.add("_xResolution", meta_info.xResolution);
  pm.add("_yResolution", meta_info.yResolution);
  pm.add("_areaWidth", meta_info.areaWidth);
  pm.add("_areaHeight", meta_info.areaHeight);
  pm.add("_aspectRatio", meta_info.aspectRatio);

  pm.extract_to(
      "_level", meta_info.levels.begin(), meta_info.levels.end(), &qe::ModelLevel::value);

  pm.extract_to("_parameters",
                 meta_info.parameters.begin(),
                 meta_info.parameters.end(),
                 &qe::ModelParameter::name);
}

// Add the time interval of the data
void add_time_info(bw::RequestParameterMap& pm,
                   const qe::MetaQueryOptions& opt,
                   const qe::MetaData& meta_info,
                   const bw::RequestParameterMap& params,
                   const Fmi::DateTime& start_time,
                   const Fmi::DateTime& end_time)
{
  const auto first_time = opt.hasFirstTime() ? std::max(opt.getFirstTime(), meta_info.firstTime)
                                             : meta_info.firstTime;

  const auto last_time =
      opt.hasLastTime() ? std::min(opt.getLastTime(), meta_info.lastTime) : meta_info.lastTime;

  pm.add("firstTime", Fmi::to_iso_extended_string(first_time) + "Z");
  pm.add("lastTime", Fmi::to_iso_extended_string(last_time) + "Z");

  // Select exactly the time interval asked for.
  const auto phenomenonBeginTime =
      (params.count(P_BEGIN)) ? std::max(start_time, first_time) : first_time;
  const auto phenomenonEndTime =
      (params.count(P_END)) ? std::min(end_time, last_time) : last_time;
  pm.add("phenomenonBeginTime", Fmi::to_iso_extended_string(phenomenonBeginTime) + "Z");
  pm.add("phenomenonEndTime", Fmi::to_iso_extended_string(phenomenonEndTime) + "Z");

}

// Add the parameters and levels specified in request
template <typename NameSet, typename LevelValueSet>
void add_params_and_levels(bw::RequestParameterMap& pm,
                           const qe::MetaData& meta_info,
                           const NameSet& req_params,
                           const NameSet& req_level_types,
                           const LevelValueSet& req_level_values,
                           const std::string& method)
{
  // Parameters specified in request
  int num_empty_param_names = 0;
  for (const auto & parameter : meta_info.parameters)
  {
    const std::string& name = parameter.name;
    if (ba::trim_copy(name).empty())
    {
      num_empty_param_names++;
    }
    else if (req_params.empty() or req_params.count(name))
    {
      pm.add("param", name);
    }
  }

  if (num_empty_param_names > 0)
  {
    using SmartMet::Engine::Querydata::ModelParameter;
    std::ostringstream msg;
    msg << SmartMet::Spine::log_time_str() << ": [WFS] [ERROR] " << method
        << ": empty parameter name found in Querydata metadata."
        << " producer='" << meta_info.producer << "',"
        << " origintime='" << (Fmi::to_iso_extended_string(meta_info.originTime) + "Z'")
        << " params=(";
    for (const auto& param : meta_info.parameters)
    {
      msg << " '" << param.name << "'";
    }
    msg << ")\n";
    std::cout << msg.str() << std::flush;
  }

  for (const auto & level : meta_info.levels)
  {
    if ((req_level_types.empty() or req_level_types.count(level.type)) and
        (req_level_values.empty() or (req_level_values.count(level.value))))
    {
      pm.add("level", level.value);
    }
  }

}
}  // namespace

bool StoredQEDownloadQueryHandler::producer_selected(const qe::MetaData& meta_info) const
{
  if (not producers.empty() and producers.count(meta_info.producer) == 0)
  {
    if (debug_level > 1)
    {
      std::ostringstream msg;
      msg << SmartMet::Spine::log_time_str() << ": [WFS] [DEBUG] ["
          << get_config()->get_query_id() << "] Skipping producer '" << meta_info.producer
          << '\n';
      std::cout << msg.str() << std::flush;
    }
    // Producer set specified and found producer does not belong to it
    return false;
  }

  return true;
}

bool StoredQEDownloadQueryHandler::model_time_selected(const qe::MetaData& meta_info,
                                                       bool strict_interval_check,
                                                       const Fmi::DateTime& start_time,
                                                       const Fmi::DateTime& end_time) const
{
  if (strict_interval_check)
  {
    // Entire interval must be provided in model for it to be selected
    if (not start_time.is_not_a_date_time() and not end_time.is_not_a_date_time() and
        ((meta_info.firstTime > start_time) or (meta_info.lastTime < end_time)))
    {
      if (debug_level > 1)
      {
        std::ostringstream msg;
        msg << SmartMet::Spine::log_time_str() << ": [WFS] [DEBUG] ["
            << get_config()->get_query_id() << "] Skipping model producer='"
            << meta_info.producer << "'"
            << " origintime='" << meta_info.originTime << "'"
            << " firstTime='" << meta_info.firstTime << "'"
            << " lastTime='" << meta_info.lastTime << "'"
            << " strict_interval_check=true\n";
        std::cout << msg.str() << std::flush;
      }
      return false;
    }
    if (start_time.is_not_a_date_time() and not end_time.is_not_a_date_time())
    {
    }
    else
    {
      Fmi::Exception exception(
          BCP, "Both or none of the parameters 'starttime' and 'endtime' must be specified!");
      exception.addParameter(WFS_EXCEPTION_CODE, WFS_OPERATION_PROCESSING_FAILED);
      throw exception;
    }
  }
  else
  {
    // It is enough that intervals overlap
    if ((not end_time.is_not_a_date_time() and (meta_info.firstTime > end_time)) or
        (not start_time.is_not_a_date_time() and (meta_info.lastTime < start_time)))
    {
      if (debug_level > 1)
      {
        std::ostringstream msg;
        msg << SmartMet::Spine::log_time_str() << ": [WFS] [DEBUG] ["
            << get_config()->get_query_id() << "] Skipping model producer='"
            << meta_info.producer << "'"
            << " origintime='" << meta_info.originTime << "'"
            << " firstTime='" << meta_info.firstTime << "'"
            << " lastTime='" << meta_info.lastTime << "'"
            << " strict_interval_check=false\n";
        std::cout << msg.str() << std::flush;
      }
      return false;
    }
  }

  return true;
}

bool StoredQEDownloadQueryHandler::add_area_info(bw::RequestParameterMap& pm,
                                                 const qe::MetaData& meta_info,
                                                 bool have_bbox,
                                                 const SmartMet::Spine::BoundingBox& requested_bbox,
                                                 const std::string& method) const
{
  auto model_boundary = get_model_boundary(meta_info, DATA_CRS_NAME, 20);
  if (model_boundary)
  {
    add_bbox_info(&pm, "modelBBox", *model_boundary);
  }

  if (have_bbox)
  {
    auto geom = bbox_intersection(requested_bbox, meta_info);
    if (not geom)
    {
      if (debug_level > 1)
      {
        std::ostringstream msg;
        msg << SmartMet::Spine::log_time_str() << ": [WFS] [DEBUG] ["
            << get_config()->get_query_id() << "] Skipping producer '" << meta_info.producer
            << " bounding box to boox check\n";
        std::cout << msg.str() << std::flush;
      }

      return false;
    }

    bool swap_coord = false;
    crs_registry.get_attribute(requested_bbox.crs, "swapCoord", &swap_coord);
    pm.add("requestedBBox", swap_coord ? requested_bbox.yMin : requested_bbox.xMin);
    pm.add("requestedBBox", swap_coord ? requested_bbox.xMin : requested_bbox.yMin);
    pm.add("requestedBBox", swap_coord ? requested_bbox.yMax : requested_bbox.xMax);
    pm.add("requestedBBox", swap_coord ? requested_bbox.xMax : requested_bbox.yMax);

    add_bbox_info(&pm, "calcBBox", *geom);

    // FIXME: intersection may sometimes return OGRGeometryCollection
    //        with more than 1 polygon. Currently add bounding box instead
    //        of boundary for such cases.
    add_boundary(&pm, "intersection", *geom);
  }
  else if (model_boundary)
  {
    add_bbox_info(&pm, "calcBBox", *model_boundary);
    add_boundary(&pm, "intersection", *model_boundary);
  }
  else
  {
    std::ostringstream msg;
    msg << SmartMet::Spine::log_time_str() << " [WFS] [WARNING] " << method
        << ": failed to get model boundary (producer='" << meta_info.producer
        << "' origin_time='" << meta_info.originTime << "'\n";
    std::cout << msg.str() << std::flush;
    return false;
  }

  return true;
}

void StoredQEDownloadQueryHandler::add_format_and_crs(bw::RequestParameterMap& pm,
                                                      const bw::RequestParameterMap& params) const
{
  // Test requested format support.
  auto req_format = params.get_optional<std::string>(P_FORMAT, default_format);
  if (req_format.empty())
    req_format = default_format;
  Fmi::ascii_tolower(req_format);
  if ((formats.find(req_format) == formats.end()))
  {
    std::ostringstream msg;
    msg << " Supported formats:";
    std::for_each(formats.begin(), formats.end(), bl::var(msg) << " '" << bl::_1 << "'");

    Fmi::Exception exception(BCP, "The requested format is not supported!");
    exception.addDetail(msg.str());
    exception.addParameter(WFS_EXCEPTION_CODE, WFS_INVALID_PARAMETER_VALUE);
    exception.addParameter("Requested format", req_format);
    throw exception.disableStackTrace();
  }

  pm.add("format", req_format);

  // Units of different packaging formats might differ from timevaluepair format.
  // The correct units must be select for the metaplugin links.
  //
  // FIXME!! Make alias lists for the units values
  // For exammple, aliases of 'grib' are 'grib1','grib2'.
  if ((req_format == "grib1") or (req_format == "grib2"))
    pm.add("units", "grib");
  else
    pm.add("units", req_format);

  int epsg = -1;
  const auto crs = params.get_single<std::string>(P_PROJECTION);
  if (not crs_registry.get_attribute(crs, "epsg", &epsg))
  {
    Fmi::Exception exception(BCP, "Failed to get EPSG code for CRS '" + crs + "'!");
    exception.addParameter(WFS_EXCEPTION_CODE, WFS_OPERATION_PARSING_FAILED);
    throw exception.disableStackTrace();
  }
  pm.add("crs", str(format("EPSG:%04d") % epsg));

}

void StoredQEDownloadQueryHandler::update_parameters(
    const bw::RequestParameterMap& params,
    int seq_id,
    std::vector<std::shared_ptr<bw::RequestParameterMap> >& result) const
{
  try
  {
    qe::MetaQueryOptions opt;

    handle_opt_param(params, P_PRODUCER, opt, &qe::MetaQueryOptions::setProducer);
    handle_opt_param(params, P_ORIGIN_TIME, opt, &qe::MetaQueryOptions::setOriginTime);

    // FIXME: provide value of strict_interval_check through parameters
    bool strict_interval_check = false;

    Fmi::DateTime start_time;
    Fmi::DateTime end_time;
    if (params.count(P_FULL_INTERVAL))
      strict_interval_check = params.get_single<int64_t>(P_FULL_INTERVAL) != 0;
    if (params.count(P_BEGIN))
      start_time = params.get_single<Fmi::DateTime>(P_BEGIN);
    if (params.count(P_END))
      end_time = params.get_single<Fmi::DateTime>(P_END);

    std::set<std::string, CaseInsensitiveLess> req_params;
    params.get<std::string>(P_PARAM, std::inserter(req_params, req_params.begin()));
    std::for_each(req_params.begin(),
                  req_params.end(),
                  boost::bind(&qe::MetaQueryOptions::addParameter, opt,  ph::_1));

    std::set<std::string, CaseInsensitiveLess> req_level_types;
    params.get<std::string>(P_LEVEL_TYPE, std::inserter(req_level_types, req_level_types.begin()));
    std::for_each(req_level_types.begin(),
                  req_level_types.end(),
                  boost::bind(&qe::MetaQueryOptions::addLevelType, opt,  ph::_1));

    std::set<float> req_level_values;
    params.get<double>(P_LEVEL_VALUE, std::inserter(req_level_values, req_level_values.begin()));
    std::for_each(req_level_values.begin(),
                  req_level_values.end(),
                  boost::bind(&qe::MetaQueryOptions::addLevelValue, opt,  ph::_1));

    SmartMet::Spine::BoundingBox requested_bbox;
    SmartMet::Spine::BoundingBox query_bbox;

    bool have_bbox = get_bounding_box(params, DATA_CRS_NAME, &requested_bbox);
    if (have_bbox)
    {
      if (debug_level > 1)
      {
        SmartMet::Spine::Value v_bbox0(requested_bbox);
        std::ostringstream msg;
        msg << SmartMet::Spine::log_time_str() << ": [WFS] [DEBUG] ["
            << get_config()->get_query_id() << "] requested_bbox=" << v_bbox0 << '\n';
        std::cout << msg.str() << std::flush;
      }
    }

    // We do not use Querydata bounding box filter
    // if (bbox.size() == 4) /* The size is either 0 or 4: it is ensured earlier. */
    //  {
    //    NFmiPoint bl(bbox.at(0), bbox.at(1));
    //    NFmiPoint ur(bbox.at(2), bbox.at(3));
    //    opt.setBoundingBox(bl, ur);
    //  }

    result.clear();

    if (debug_level > 0)
    {
      dump_meta_query_options(opt);
    }

    bw::FeatureID feature_id(get_config()->get_query_id(), params.get_map(true), seq_id);

    const auto md_list = q_engine->getEngineMetadata(opt);
    const std::string method = METHOD_NAME;

    for (const auto& meta_info : md_list)
    {
      if (not producer_selected(meta_info))
        continue;

      if (not model_time_selected(meta_info, strict_interval_check, start_time, end_time))
        continue;

      std::shared_ptr<RequestParameterMap> pm(new RequestParameterMap(true));

      if (debug_level > 1)
      {
        std::ostringstream msg;
        msg << SmartMet::Spine::log_time_str() << ": [WFS] [DEBUG] ["
            << get_config()->get_query_id() << "] Found producer '" << meta_info.producer << '\n';
        std::cout << msg.str() << std::flush;
      }

      if (not add_area_info(*pm, meta_info, have_bbox, requested_bbox, method))
        continue;

      add_model_info(*pm, meta_info);

      pm->add("producer", meta_info.producer);
      pm->add("originTime", Fmi::to_iso_extended_string(meta_info.originTime) + "Z");

      feature_id.erase_param(P_PRODUCER);
      feature_id.erase_param(P_ORIGIN_TIME);
      feature_id.add_param(P_PRODUCER, meta_info.producer);
      feature_id.add_param(P_ORIGIN_TIME, meta_info.originTime);
      pm->add("featureId", feature_id.get_id());

      add_time_info(*pm, opt, meta_info, params, start_time, end_time);

      add_params_and_levels(
          *pm, meta_info, req_params, req_level_types, req_level_values, method);

      add_format_and_crs(*pm, params);

      // FIXME: maybe some combined data also is required

      result.push_back(pm);
    }
  }
  catch (...)
  {
    throw Fmi::Exception::Trace(BCP, "Operation failed!");
  }
}

std::shared_ptr<OGRPolygon> StoredQEDownloadQueryHandler::get_model_boundary(
    const SmartMet::Engine::Querydata::MetaData& meta_info,
    const std::string& crs_name,
    int num_side_points) const
{
  try
  {
    // TODO TODO: THIS PLACE HAD STRANGE CODE, SIMPLIFIED IT A LOT
    auto q = q_engine->get(meta_info.producer, meta_info.originTime);

    if (!q->isArea())
      return {};

    const NFmiArea& area = q->area();
    std::shared_ptr<OGRPolygon> model_area(new OGRPolygon);
    SmartMet::Plugin::WFS::get_latlon_boundary(&area, model_area.get(), num_side_points);

    auto transformation = crs_registry.create_transformation(DATA_CRS_NAME, crs_name);
    transformation->transform(*model_area);

    return model_area;
  }
  catch (...)
  {
    throw Fmi::Exception::Trace(BCP, "Operation failed!");
  }
}

std::shared_ptr<OGRGeometry> StoredQEDownloadQueryHandler::bbox_intersection(
    const SmartMet::Spine::BoundingBox& bbox,
    const SmartMet::Engine::Querydata::MetaData& meta_info) const
{
  try
  {
    // TODO TODO: STRANGE CODE WAS HERE
    const int BBOX_NPOINTS = 10;
    std::shared_ptr<OGRGeometry> result;

    auto q = q_engine->get(meta_info.producer, meta_info.originTime);

    if (!q->isArea())
      return result;

    const NFmiArea& area = q->area();

    OGRPolygon query_bbox;
    auto transform_to_epsg4326 = crs_registry.create_transformation(bbox.crs, DATA_CRS_NAME);
    bbox2polygon(bbox, &query_bbox, BBOX_NPOINTS);
    transform_to_epsg4326->transform(query_bbox);

    const NFmiRect& rect = area.XYArea();

    auto model_area = SmartMet::Engine::Gis::bbox2polygon(rect);

#if 0    
    std::cout << METHOD_NAME << ": " << meta_info.producer << "["
              << Fmi::date_time::to_simple_string(meta_info.originTime) << "]" << std::endl;
    std::cout << METHOD_NAME << ": model_area='" << Engine::Gis::WKT(*model_area) << "'"
              << std::endl;
#endif

    ToXYVisitor toxy(area);
    query_bbox.accept(&toxy);

#if 0    
    std::cout << METHOD_NAME << ": query_bbox after ='" << Engine::Gis::WKT(query_bbox) << "'"
              << std::endl;
#endif

    OGRGeometry* intersection = model_area->Intersection(&query_bbox);
    if (intersection and not intersection->IsEmpty())
    {
      result.reset(intersection);
      ToLatLonVisitor tolatlon(area);
      result->accept(&tolatlon);

#if 0      
      if (result)
        std::cout << METHOD_NAME << ": INTERSECTION='" << Engine::Gis::WKT(*result) << "'"
                  << std::endl;
#endif
    }
    else if (intersection)
    {
    }
    else
    {
      int last_err = CPLGetLastErrorNo();
      if (last_err != CPLE_None)
      {
        throw Fmi::Exception(BCP, str(format("GDAL error: %1%") % last_err))
            .addParameter("GDAL error", CPLGetLastErrorMsg());
      }
    }

    return result;
  }
  catch (...)
  {
    throw Fmi::Exception::Trace(BCP, "Operation failed!");
  }
}

void StoredQEDownloadQueryHandler::add_bbox_info(RequestParameterMap* param_map,
                                                 const std::string& name,
                                                 const OGRGeometry& geom) const
{
  try
  {
    OGREnvelope envelope;
    geom.getEnvelope(&envelope);

    param_map->add(name, envelope.MinX);
    param_map->add(name, envelope.MinY);
    param_map->add(name, envelope.MaxX);
    param_map->add(name, envelope.MaxY);
  }
  catch (...)
  {
    throw Fmi::Exception::Trace(BCP, "Operation failed!");
  }
}

void StoredQEDownloadQueryHandler::add_boundary(RequestParameterMap* param_map,
                                                const std::string& name,
                                                OGRGeometry& geom) const
{
  try
  {
    const auto geom_type = geom.getGeometryType();
    if (geom_type == wkbPolygon)
    {
      auto& polygon = dynamic_cast<OGRPolygon&>(geom);
      OGRLinearRing* exterior = polygon.getExteriorRing();
      const int numPoints = exterior->getNumPoints();
      for (int i = 0; i < numPoints; i++)
      {
        param_map->add(name, str(format("%.4f %.4f") % exterior->getX(i) % exterior->getY(i)));
      }
    }
    else
    {
      // Currently just output bounding box (OGREnvelope). Could
      // be improved sometimes if needed
      add_bbox_info(param_map, name, geom);
    }
  }
  catch (...)
  {
    throw Fmi::Exception::Trace(BCP, "Operation failed!");
  }
}

namespace
{
using namespace SmartMet::Plugin::WFS;

std::shared_ptr<SmartMet::Plugin::WFS::StoredQueryHandlerBase>
wfs_stored_qe_download_handler_create(SmartMet::Spine::Reactor* reactor,
                                      const StoredQueryConfig::Ptr& config,
                                      PluginImpl& plugin_data,
                                      const std::optional<std::string>& template_file_name)
{
  try
  {
    StoredAtomQueryHandlerBase* qh =
        new StoredQEDownloadQueryHandler(reactor, config, plugin_data, template_file_name);
    std::shared_ptr<SmartMet::Plugin::WFS::StoredQueryHandlerBase> result(qh);
    return result;
  }
  catch (...)
  {
    throw Fmi::Exception::Trace(BCP, "Operation failed!");
  }
}
}  // namespace

SmartMet::Plugin::WFS::StoredQueryHandlerFactoryDef wfs_stored_qe_download_handler_factory(
    &wfs_stored_qe_download_handler_create);

/**

@page WFS_SQ_QE_DOWNLOAD_HANDLER Stored Query handlers for Querydata data download

@section WFS_QE_DOWNLOAD_HANDLER_INTRO Introduction

This stored query handler provides supports for atom queries for grid data download from
<a href="../../dlsplugin/html/index.html">Download plugin</a>.

<table border="1">
  <tr>
     <td>Implementation</td>
     <td>SmartMet::Plugin::WFS::StoredQEDownloadQueryHandler</td>
  </tr>
  <tr>
    <td>Constructor name (for stored query configuration)</td>
    <td>@b wfs_stored_qe_download_handler_factory</td>
  </tr>
</table>

@section WFS_SQ_QE_DOWNLOAD_HANDLER_PARAMS Query handler built-in parameters

The following stored query handler parameter groups are being used by this stored query handler:
- @ref WFS_SQ_PARAM_BBOX

Additionally to parameters from these groups the following parameters are also in use

<table border="1">

<tr>
<th>Entry name</th>
<th>Type</th>
<th>Data type</th>
<th>Description</th>
</tr>

<tr>
  <td>producer</td>
  <td>@ref WFS_CFG_ARRAY_PARAM_TMPL (size 0 or 1)</td>
  <td>string</td>
  <td>Specifies which models to use</td>
</tr>

<tr>
  <td>originTime</td>
  <td>@ref WFS_CFG_ARRAY_PARAM_TMPL (size 0 or 1)</td>
  <td>time</td>
  <td>Model origin time/td>
</tr>

<tr>
  <td>beginTime</td>
  <td>@ref WFS_CFG_ARRAY_PARAM_TMPL (size 0 or 1)</td>
  <td>time</td>
  <td>Specifies the time of the begin of time interval when present</td>
</tr>

<tr>
  <td>endTime</td>
  <td>@ref WFS_CFG_ARRAY_PARAM_TMPL (size 0 or 1)</td>
  <td>time</td>
  <td>Specifies the end of time interval when present</td>
</tr>

<tr>
  <td>fullInterval</td>
  <td>@ref WFS_CFG_SCALAR_PARAM_TMPL</td>
  <td>integer</td>
  <td>If non zero then full specified time interval must be present
      in model data for model to be used. Otherwise overlapping is
       sufficient</td>
</tr>

<tr>
  <td>meteoParam</td>
  <td>@ref WFS_CFG_ARRAY_PARAM_TMPL</td>
  <td>string</td>
  <td>Provides meteo parameters to query</td>
</tr>

<tr>
  <td>levelType</td>
  <td>@ref WFS_CFG_ARRAY_PARAM_TMPL</td>
  <td>string</td>
  <td>Provides model level types to query. Empty array causes all
      available level types to be used</td>
</tr>

<tr>
  <td>levelValue</td>
  <td>@ref WFS_CFG_ARRAY_PARAM_TMPL</td>
  <td>double</td>
  <td>Provides level values to query. Empty array causes all
      available level values to be accepted</td>
</tr>

<tr>
  <td>format</td>
  <td>@ref WFS_CFG_ARRAY_PARAM_TMPL (size 0 or 1)</td>
  <td>string</td>
  <td>Output format to use for data queries (default @b grib2 ).
      If other default format is defined it must also define into
      @b formats list.</td>
</tr>

<tr>
  <td>projection</td>
  <td>@ref WFS_CFG_ARRAY_PARAM_TMPL (size 0 or 1)</td>
  <td>string</td>
  <td>Coordinate projection to use</td>
</tr>

</table>

@section WFS_SQ_QE_DOWNLOAD_HANDLER_CONFIG_ENTRIES Additional configuration entries

This section describes this stored query handler configuration parameters which does not map to
stored query parameters
and must be specified on top level of stored query configuration file when present

<table border="1">

<tr>
<th>Entry name</th>
<th>Type</th>
<th>Use</th>
<th>Description</th>
</tr>

<tr>
  <td>formats</td>
  <td>array of strings</td>
  <td>optional (default grib2,grib1,netcdf)</td>
  <td>Specifies output file formats (see format parameter). @b grib2 format is supported
      even when it is not defined at the array. If other than default file types are
      specified review of results_for_grid template is recommended.</td>
</tr>

<tr>
  <td>producers</td>
  <td>array of string</td>
  <td>optional (default empty array)</td>
  <td>Specifies supported producers. All producers available to Querydata are supported if
      an empty array is provided</td>
</tr>

<tr>
  <td>url_template</td>
  <td>@ref WFS_CFG_URL_TEMPLATE "cfgUrlTemplate"</td>
  <td>mandatory</td>
  <td>Specifies a template for generating data download URL</td>
</tr>

*/
