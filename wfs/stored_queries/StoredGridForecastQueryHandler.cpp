#include "stored_queries/StoredGridForecastQueryHandler.h"
#include "FeatureID.h"
#include "PluginImpl.h"
#include "QueryBase.h"
#include "StoredForecastQueryHandler.h"
#include "StoredQuery.h"
#include "StoredQueryConfig.h"
#include "StoredQueryHandlerFactories.h"
#include "StoredQueryHandlerFactoryDef.h"
#include "StoredQueryParamRegistry.h"
#include "SupportsExtraHandlerParams.h"
#include "WfsConvenience.h"
#include "WfsException.h"
#include <boost/format.hpp>
#include <ctpp2/CDT.hpp>
#include <engines/geonames/Engine.h>
#include <engines/grid/Engine.h>
#include <engines/grid/ParameterDetails.h>
#include <grid-content/contentServer/definition/GenerationInfo.h>
#include <grid-content/contentServer/definition/ProducerInfo.h>
#include <grid-content/queryServer/definition/ParameterValues.h>
#include <grid-content/queryServer/definition/Query.h>
#include <grid-content/queryServer/definition/QueryConfigurator.h>
#include <grid-content/queryServer/definition/QueryParameter.h>
#include <grid-content/queryServer/definition/ServiceResults.h>
#include <grid-files/common/AdditionalParameters.h>
#include <grid-files/common/AttributeList.h>
#include <grid-files/common/Coordinate.h>
#include <grid-files/common/GeneralFunctions.h>
#include <grid-files/common/Typedefs.h>
#include <grid-files/grid/GridValue.h>
#include <grid-files/grid/GridValueList.h>
#include <grid-files/identification/GridDef.h>
#include <macgyver/Cancellation.h>
#include <macgyver/DateTime.h>
#include <macgyver/Exception.h>
#include <macgyver/StringConversion.h>
#include <macgyver/TimeFormatter.h>
#include <macgyver/TimeParser.h>
#include <macgyver/ValueFormatter.h>
#include <newbase/NFmiParameterName.h>
#include <newbase/NFmiPoint.h>
#include <spine/Reactor.h>
#include <spine/Table.h>
#include <timeseries/TimeSeries.h>
#include <timeseries/TimeSeriesGeneratorOptions.h>
#include <timeseries/TimeSeriesInclude.h>
#include <timeseries/TimeSeriesTypes.h>
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <iostream>
#include <list>
#include <map>
#include <set>
#include <strings.h>
#include <utility>

namespace SmartMet::ContentServer
{
class ServiceInterface;
}  // namespace SmartMet::ContentServer
namespace SmartMet::TimeSeries
{
class ParameterFactory;
}  // namespace SmartMet::TimeSeries

using boost::format;
using boost::str;

namespace SmartMet
{
namespace Plugin
{
namespace WFS
{
const char* StoredGridForecastQueryHandler::P_MODEL = "model";
const char* StoredGridForecastQueryHandler::P_ORIGIN_TIME = "originTime";
const char* StoredGridForecastQueryHandler::P_LEVEL_HEIGHTS = "levelHeights";
const char* StoredGridForecastQueryHandler::P_LEVEL = "level";
const char* StoredGridForecastQueryHandler::P_LEVEL_TYPE = "levelType";
const char* StoredGridForecastQueryHandler::P_PARAM = "param";
const char* StoredGridForecastQueryHandler::P_FIND_NEAREST_VALID = "findNearestValid";
const char* StoredGridForecastQueryHandler::P_LOCALE = "locale";
const char* StoredGridForecastQueryHandler::P_MISSING_TEXT = "missingText";
const char* StoredGridForecastQueryHandler::P_CRS = "crs";

namespace
{
struct StationRec
{
  std::string geoid;
  std::string name;
  std::string lat;
  std::string lon;
  std::string elev;
};
}  // namespace

StoredGridForecastQueryHandler::StoredGridForecastQueryHandler(
    Spine::Reactor* reactor,
    const StoredQueryConfig::Ptr& config,
    PluginImpl& plugin_impl,
    const std::optional<std::string>& template_file_name)
    :

      StoredQueryParamRegistry(config),
      SupportsExtraHandlerParams(config, false),
      RequiresGridEngine(reactor),
      RequiresGeoEngine(reactor),
      StoredQueryHandlerBase(reactor, config, plugin_impl, template_file_name),
      SupportsLocationParameters(reactor, config, SUPPORT_KEYWORDS | INCLUDE_GEOIDS),
      SupportsTimeParameters(config),
      SupportsTimeZone(reactor, config),
      ind_geoid(add_param(common_params, "geoid", Spine::Parameter::Type::DataIndependent)),
      ind_epoch(add_param(common_params, "time", Spine::Parameter::Type::DataIndependent)),
      ind_place(add_param(common_params, "name", Spine::Parameter::Type::DataIndependent)),
      ind_lat(add_param(common_params, "latitude", Spine::Parameter::Type::DataIndependent)),
      ind_lon(add_param(common_params, "longitude", Spine::Parameter::Type::DataIndependent)),
      ind_elev(add_param(common_params, "elevation", Spine::Parameter::Type::DataIndependent)),
      ind_level(add_param(common_params, "level", Spine::Parameter::Type::DataIndependent)),
      ind_region(add_param(common_params, "region", Spine::Parameter::Type::DataIndependent)),
      ind_country(add_param(common_params, "countryname", Spine::Parameter::Type::DataIndependent)),
      ind_country_iso(add_param(common_params, "iso2", Spine::Parameter::Type::DataIndependent)),
      ind_localtz(add_param(common_params, "localtz", Spine::Parameter::Type::DataIndependent))
{
  try
  {
    register_array_param<std::string>(
        P_MODEL,
        ""
        );

    register_scalar_param<Fmi::DateTime>(
        P_ORIGIN_TIME,
        "",
        false
        );

    register_array_param<double>(
        P_LEVEL_HEIGHTS,
        "",
        0,
        99
        );

    register_array_param<int64_t>(
        P_LEVEL,
        "",
        0,
        99);

    register_scalar_param<std::string>(
        P_LEVEL_TYPE,
        ""
        );

    register_array_param<std::string>(
        P_PARAM,
        "An array of fields whose values should be returned in the response.",
        1,
        99
        );

    register_scalar_param<int64_t>(
        P_FIND_NEAREST_VALID,
        ""
        );

    register_scalar_param<std::string>(
        P_LOCALE,
        "value of the Locale (for example fi_FI.UTF8)."
        );

    register_scalar_param<std::string>(
        P_MISSING_TEXT,
        "value that is returned when the value of the requested numeric field is missing."
        );

    register_scalar_param<std::string>(
        P_CRS,
        "coordinate projection used in the response."
        );

    max_np_distance = config->get_optional_config_param<double>("maxNpDistance", -1.0);
    separate_groups = config->get_optional_config_param<bool>("separateGroups", false);
  }
  catch (...)
  {
    throw Fmi::Exception(BCP, "Operation failed!", nullptr);
  }
}

StoredGridForecastQueryHandler::~StoredGridForecastQueryHandler() = default;

std::string StoredGridForecastQueryHandler::get_handler_description() const
{
    return "Forecast data (general) from the grid engine";
}

std::string StoredGridForecastQueryHandler::get_cache_key_qualifier(
    const RequestParameterMap& params) const
{
  try
  {
    // An explicitly requested origin time is already part of the cache key.
    if (params.count(P_ORIGIN_TIME) > 0)
      return {};

    std::vector<std::string> models;
    params.get<std::string>(P_MODEL, std::back_inserter(models));

    return get_grid_generation_qualifier(models);
  }
  catch (...)
  {
    throw Fmi::Exception::Trace(BCP, "Operation failed!");
  }
}

void StoredGridForecastQueryHandler::init_handler()
{
  try
  {
    auto* reactor = get_reactor();

    geo_engine = reactor->getEngine<SmartMet::Engine::Geonames::Engine>("Geonames");
    grid_engine = reactor->getEngine<SmartMet::Engine::Grid::Engine>("grid");
  }
  catch (...)
  {
    throw Fmi::Exception(BCP, "Operation failed!", nullptr);
  }
}

void StoredGridForecastQueryHandler::set_group_info(CTPP::CDT& group,
                                                    const Query& query,
                                                    FeatureID& feature_id) const
{
  if (query.origin_time)
  {
    const std::string origin_time_str =
        Fmi::to_iso_extended_string(*query.origin_time) + "Z";
    group["dataOriginTime"] = origin_time_str;
    group["resultTime"] = origin_time_str;
  }

  for (std::size_t i = query.first_data_ind; i <= query.last_data_ind; i++)
  {
    const std::string& name = query.data_params.at(i).name();
    feature_id.erase_param(P_PARAM);
    feature_id.add_param(P_PARAM, name);
    group["paramList"][i - query.first_data_ind]["name"] = name;
    group["paramList"][i - query.first_data_ind]["featureId"] = feature_id.get_id();
  }

  group["metadata"]["boundingBox"]["lowerLeft"]["lat"] = query.bottom_left.Y();
  group["metadata"]["boundingBox"]["lowerLeft"]["lon"] = query.bottom_left.X();

  group["metadata"]["boundingBox"]["lowerRight"]["lat"] = query.bottom_right.Y();
  group["metadata"]["boundingBox"]["lowerRight"]["lon"] = query.bottom_right.X();

  group["metadata"]["boundingBox"]["upperLeft"]["lat"] = query.top_left.Y();
  group["metadata"]["boundingBox"]["upperLeft"]["lon"] = query.top_left.X();

  group["metadata"]["boundingBox"]["upperRight"]["lat"] = query.top_right.Y();
  group["metadata"]["boundingBox"]["upperRight"]["lon"] = query.top_right.X();

  group["producerName"] = query.producer_name;
#ifdef ENABLE_MODEL_PATH
  group["modelPath"] = query.model_path;
#endif

}

void StoredGridForecastQueryHandler::set_group_data(
    CTPP::CDT& group,
    const Query& query,
    const std::pair<std::multimap<int, std::string>::const_iterator,
                    std::multimap<int, std::string>::const_iterator>& site_range,
    const std::multimap<std::string, std::size_t>& result_map,
    const TransformationPtr& transformation,
    bool show_height) const
{
  std::size_t station_ind = 0;
  std::size_t row_counter = 0;

  Fmi::DateTime interval_begin = Fmi::DateTime::POS_INFINITY;
  Fmi::DateTime interval_end = Fmi::DateTime::NEG_INFINITY;

  for (auto site_iter = site_range.first; site_iter != site_range.second; ++site_iter)
  {
    const auto& geo_id = site_iter->second;
    auto row_range = result_map.equal_range(geo_id);
    Fmi::TimeZonePtr tzp;
    for (auto row_iter = row_range.first; row_iter != row_range.second; ++row_iter)
    {
      std::size_t i = row_iter->second;
      if (row_iter == row_range.first)
      {
        tzp = set_station_info(group["stationList"][station_ind],
                               query,
                               i,
                               geo_id,
                               transformation,
                               show_height);
        station_ind++;
      }

      CTPP::CDT& row_data = group["returnArray"][row_counter++];

      Fmi::DateTime epoch =
          set_row_data(row_data, query, i, transformation, show_height, tzp);

      interval_begin = i == 0 ? epoch : std::min(interval_begin, epoch);
      interval_end = i == 0 ? epoch : std::max(interval_end, epoch);
    }
  }

  group["phenomenonStartTime"] = Fmi::to_iso_extended_string(interval_begin) + "Z";
  group["phenomenonEndTime"] = Fmi::to_iso_extended_string(interval_end) + "Z";
}

Fmi::TimeZonePtr StoredGridForecastQueryHandler::set_station_info(
    CTPP::CDT& station,
    const Query& query,
    std::size_t i,
    const std::string& geo_id,
    const TransformationPtr& transformation,
    bool show_height) const
{
  const std::string name = query.result->get(ind_place, i);
  const std::string country_code = query.result->get(ind_country_iso, i);
  const std::string country = query.result->get(ind_country, i);
  const std::string region = query.result->get(ind_region, i);
  const std::string localtz = query.result->get(ind_localtz, i);
  const double latitude = Fmi::stod(query.result->get(ind_lat, i));
  const double longitude = Fmi::stod(query.result->get(ind_lon, i));
  Fmi::TimeZonePtr tzp = get_tz_for_site(longitude, latitude, query.tz_name);
  station["geoid"] = geo_id;
  station["name"] = name;
  set_2D_coord(
      transformation, latitude, longitude, station);
  if (show_height)
  {
    station["elev"] = query.result->get(ind_elev, i);
  }

  station["iso2"] = country_code;
  station["country"] = country;
  station["localtz"] = localtz;
  if ((country_code == "FI") or (name != region))
  {
    station["region"] = region;
  }


  return tzp;
}

Fmi::DateTime StoredGridForecastQueryHandler::set_row_data(CTPP::CDT& row_data,
                                                         const Query& query,
                                                         std::size_t i,
                                                         const TransformationPtr& transformation,
                                                         bool show_height,
                                                         const Fmi::TimeZonePtr& tzp) const
{
  static const long ref_jd = Fmi::Date(1970, 1, 1).julian_day();

  set_2D_coord(transformation,
               query.result->get(ind_lat, i),
               query.result->get(ind_lon, i),
               row_data);

  if (show_height)
  {
    row_data["elev"] = query.result->get(ind_level, i);
  }

  Fmi::DateTime epoch = Fmi::TimeParser::parse_iso(query.result->get(ind_epoch, i));
  long long jd = epoch.date().julian_day();
  long seconds = epoch.time_of_day().total_seconds();
  INT_64 s_epoch = 86400LL * (jd - ref_jd) + seconds;
  row_data["epochTime"] = s_epoch;
  row_data["epochTimeStr"] = format_local_time(epoch, tzp);

  for (std::size_t k = query.first_data_ind; k <= query.last_data_ind; k++)
  {
    row_data["data"][k - query.first_data_ind] =
        remove_trailing_0(query.result->get(k, i));
  }


  return epoch;
}

void StoredGridForecastQueryHandler::query(const StoredQuery& stored_query,
                                           const std::string& language,
                                           const std::optional<std::string>&  /*hostname*/,
                                           std::ostream& output) const
{
  try
  {
    int debug_level = get_config()->get_debug_level();
    if (debug_level > 0)
      stored_query.dump_query_info(std::cout);

    StoredForecastQueryHandler::Query query(get_config());

    query.language = language;
    const auto& params = stored_query.get_param_map();

    try
    {
      // Parsing request parameters
      try
      {
        Fmi::ValueFormatterParam vf_param;

        query.missing_text = params.get_single<std::string>(P_MISSING_TEXT);
        vf_param.missingText = query.missing_text;
        query.set_locale(params.get_single<std::string>(P_LOCALE));
        query.max_distance = params.get_single<double>(P_MAX_DISTANCE);
        query.max_np_distance = max_np_distance > 0.0 ? max_np_distance : query.max_distance;
        query.keyword = params.get_optional<std::string>(P_KEYWORD, "");
        query.find_nearest_valid_point = params.get_single<int64_t>(P_FIND_NEAREST_VALID) != 0;
        query.tz_name = get_tz_name(params);

        parse_models(params, query);
        get_location_options(params, query.language, &query.locations);

        parse_level_heights(params, query);
        parse_levels(params, query);
        parse_params(params, query);
        query.value_formatter.reset(new Fmi::ValueFormatter(vf_param));
        query.time_formatter.reset(Fmi::TimeFormatter::create("iso"));
        parse_times(params, query);

        const auto crs = params.get_single<std::string>(P_CRS);
        auto transformation =
            plugin_impl.get_crs_registry().create_transformation("urn:ogc:def:crs:EPSG::4326", crs);
        bool show_height = false;
        std::string proj_uri = "UNKNOWN";
        std::string proj_epoch_uri = "UNKNOWN";
        plugin_impl.get_crs_registry().get_attribute(crs, "showHeight", &show_height);
        plugin_impl.get_crs_registry().get_attribute(crs, "projUri", &proj_uri);
        plugin_impl.get_crs_registry().get_attribute(crs, "projEpochUri", &proj_epoch_uri);

        query.result = extract_forecast(query);
        const std::size_t num_rows = query.result->rows().size();

        std::set<std::string> geo_id_set;
        std::multimap<int, std::string> group_map;
        std::multimap<std::string, std::size_t> result_map;
        for (std::size_t i = 0; i < num_rows; i++)
        {
          const std::string geo_id = query.result->get(ind_geoid, i);
          result_map.insert(std::make_pair(geo_id, i));
          geo_id_set.insert(geo_id);
        }

        std::size_t num_groups = 0;
        for (const auto & geo_id : geo_id_set)
        {
          group_map.insert(std::make_pair(num_groups, geo_id));
          if (separate_groups)
            num_groups++;
        }

        if (not separate_groups and (!geo_id_set.empty()))
          num_groups++;

        CTPP::CDT hash;

        hash["language"] = language;

        hash["responseTimestamp"] =
            Fmi::to_iso_extended_string(get_plugin_impl().get_time_stamp()) + "Z";
        hash["numMatched"] = num_groups;
        hash["numReturned"] = num_groups;
        hash["numParam"] = query.last_data_ind - query.first_data_ind + 1;

        hash["fmi_apikey"] = QueryBase::FMI_APIKEY_SUBST;
        hash["fmi_apikey_prefix"] = QueryBase::FMI_APIKEY_PREFIX_SUBST;
        hash["hostname"] = QueryBase::HOSTNAME_SUBST;
        hash["protocol"] = QueryBase::PROTOCOL_SUBST;
        hash["srsName"] = proj_uri;
        hash["srsDim"] = show_height ? 3 : 2;
        hash["srsEpochName"] = proj_epoch_uri;
        hash["srsEpochDim"] = show_height ? 4 : 3;

        int sq_id = stored_query.get_query_id();
        const char* location_params[] = {P_PLACES, P_LATLONS, P_GEOIDS, P_KEYWORD};

        for (std::size_t group_id = 0; group_id < num_groups; group_id++)
        {
          Fmi::check_cancelled();

          CTPP::CDT& group = hash["groups"][group_id];

          FeatureID feature_id(get_config()->get_query_id(), params.get_map(true), sq_id);
          for (auto & location_param : location_params)
          {
            feature_id.erase_param(location_param);
          }
          auto geoid_range = group_map.equal_range(group_id);
          for (auto it = geoid_range.first; it != geoid_range.second; ++it)
          {
            feature_id.add_param(P_GEOIDS, it->second);
          }
          group["featureId"] = feature_id.get_id();

          group["groupId"] = str(format("%1%-%2%") % sq_id % (group_id + 1));
          set_group_info(group, query, feature_id);

          set_group_data(group,
                         query,
                         group_map.equal_range(group_id),
                         result_map,
                         transformation,
                         show_height);
        }

        // printf("BBOX %f,%f  %f,%f  %f,%f  %f,%f\n", query.top_left.X(), query.top_left.Y(),
        // query.top_right.X(), query.top_right.Y(), query.bottom_left.X(), query.bottom_left.Y(),
        //    query.bottom_right.X(), query.bottom_right.Y());

        format_output(hash, output, stored_query.get_use_debug_format());
      }
      catch (...)
      {
        Fmi::Exception exception(BCP, "Operation parsing failed!", nullptr);
        exception.addParameter(WFS_EXCEPTION_CODE, WFS_OPERATION_PARSING_FAILED);
        throw exception;
      }
    }
    catch (...)
    {
      Fmi::Exception exception(BCP, "Operation parsing failed!", nullptr);
      if (exception.getExceptionByParameterName(WFS_EXCEPTION_CODE) == nullptr)
        exception.addParameter(WFS_EXCEPTION_CODE, WFS_OPERATION_PARSING_FAILED);
      exception.addParameter(WFS_LANGUAGE, query.language);
      throw exception;
    }
  }
  catch (...)
  {
    throw Fmi::Exception(BCP, "Operation failed!", nullptr);
  }
}

namespace
{
// Throw the error of a failed grid query
[[noreturn]] void throw_query_server_error(int result)
{
  Fmi::Exception exception(BCP, "The query server returns an error message!");
  exception.addParameter("Result", std::to_string(result));
  exception.addParameter("Message", QueryServer::getResultString(result));

  switch (result)
  {
    case QueryServer::Result::NO_PRODUCERS_FOUND:
      exception.addDetail(
          "The reason for this situation is usually that the given producer is unknown");
      exception.addDetail(
          "or there are no producer list available in the grid engine's configuration file.");
      break;
    default:
      break;
  }
  throw exception;
}

// The maximum number of values the parameter has in a single timestep
uint max_values_per_timestep(const QueryServer::QueryParameter& param)
{
  uint vLen = 0;
  if (!param.mValueList.empty())
  {
    // ### Going through all timesteps.

    uint timestepCount = param.mValueList.size();
    for (uint x = 0; x < timestepCount; x++)
    {
      uint vv = param.mValueList[x]->mValueList.getLength();
      vLen = std::max(vv, vLen);
    }
  }
  return vLen;
}

// Set value 'v' of a parameter at time 'values' to the output. Only parameters which have a
// single value in the timestep are output.
void set_grid_value(const Query& wfsQuery,
                    QueryServer::ParameterValues& values,
                    const QueryServer::QueryParameter& param,
                    uint v,
                    uint vLen,
                    uint col,
                    uint row,
                    const Table_sptr& output)
{
  T::GridValue val;
  if (values.mValueList.getGridValueByIndex(v, val) &&
      (val.mValue != ParamValueMissing || !val.mValueString.empty()))
  {
    if (!val.mValueString.empty())
    {
      // The parameter value is a string
      if (vLen == 1)
      {
        // The parameter has only single value in the timestep
        output->set(col, row, val.mValueString);
      }
      else
      {
        // The parameter has multiple values in the same timestep
      }
    }
    else
    {
      // The parameter value is numeric
      if (vLen == 1)
      {
        // The parameter has only single value in the timestep

        int precision = 6;
        if (param.mPrecision >= 0)
          precision = param.mPrecision;

        std::string ss = wfsQuery.value_formatter->format(val.mValue, precision);
        output->set(col, row, ss);
        // output->set(col, row, std::to_string(val->mValue));
      }
      else
      {
        // The parameter has multiple values in the same timestep
      }
    }
  }
  else
  {
    // The parameter value is missing
    if (vLen == 1)
    {
      // The parameter has only single value in the timestep
      output->set(col, row, wfsQuery.missing_text);
    }
    else
    {
      // The parameter has multiple values in the same timestep
    }
  }
}

// Set the values of a parameter the query returned values for
void set_data_values(const Query& wfsQuery,
                     QueryServer::QueryParameter& param,
                     uint vLen,
                     uint tLen,
                     uint col,
                     uint rows,
                     const Table_sptr& output,
                     uint& lastRow,
                     T::GenerationId& generationId,
                     uint& geometryId)
{
  for (uint v = 0; v < vLen; v++)
  {
    for (uint t = 0; t < tLen; t++)
    {
      if (generationId == 0)
        generationId = param.mValueList[t]->mGenerationId;

      uint row = rows + t;
      lastRow = std::max(row, lastRow);

      if (!wfsQuery.have_model_area)
      {
        if (geometryId == 0 && param.mValueList[t]->mGeometryId != 0)
          geometryId = param.mValueList[t]->mGeometryId;
      }

      set_grid_value(wfsQuery, *param.mValueList[t], param, v, vLen, col, row, output);
    }
  }
}

// The level of the first parameter having a level at time index 't'
int level_value_at(QueryServer::Query& gridQuery, int pLen, uint t)
{
  int idx = 0;

  int levelValue = 0;
  while (idx < pLen && levelValue == 0)
  {
    if (gridQuery.mQueryParameterList[idx].mValueList[t]->mParameterLevel > 0)
    {
      levelValue = gridQuery.mQueryParameterList[idx].mValueList[t]->mParameterLevel;
      if (gridQuery.mQueryParameterList[idx].mValueList[t]->mParameterLevelId == 2)
        levelValue = levelValue / 100;
    }

    idx++;
  }
  return levelValue;
}
}  // namespace

uint StoredGridForecastQueryHandler::processGridQuery(Query& wfsQuery,
                                                      const std::string& tag,
                                                      const Spine::LocationPtr& loc,
                                                      const std::string& country,
                                                      QueryServer::Query& gridQuery,
                                                      const Table_sptr& output,
                                                      uint rowCount) const
{
  try
  {
    if (!grid_engine || !grid_engine->isEnabled())
      throw Fmi::Exception(BCP, "The grid-engine is disabled!");

    std::shared_ptr<ContentServer::ServiceInterface> contentServer =
        grid_engine->getContentServer_sptr();
    TS::Value missing_value = TS::None();
    std::string timezoneName = loc->timezone;
    Fmi::TimeZonePtr localtz = itsTimezones.time_zone_from_string(loc->timezone);
    Fmi::TimeZonePtr tz = localtz;
    uint lastRow = rowCount;
    T::GenerationId generationId = 0;
    uint geometryId = 0;

    if (wfsQuery.tz_name != "localtime")
    {
      timezoneName = wfsQuery.tz_name;
      tz = itsTimezones.time_zone_from_string(timezoneName);
    }

    AdditionalParameters additionalParameters(
        itsTimezones, *wfsQuery.output_locale, *wfsQuery.time_formatter, *wfsQuery.value_formatter);

    int result = grid_engine->executeQuery(gridQuery);
    if (result != 0)
      throw_query_server_error(result);

    // Going through all parameters

    int pLen = (int)gridQuery.mQueryParameterList.size();
    for (int p = 0; p < pLen; p++)
    {
      // Counting the number of values that the parameter can have in single timestep.

      auto& param = gridQuery.mQueryParameterList[p];
      uint vLen = max_values_per_timestep(param);

      uint rLen = (uint)param.mValueList.size();
      uint tLen = (uint)gridQuery.mForecastTimeList.size();

      uint col = p;
      uint rows = rowCount;

      if (vLen > 0 && rLen <= tLen)
      {
        // The query has returned at least some values for the parameter.

        set_data_values(
            wfsQuery, param, vLen, tLen, col, rows, output, lastRow, generationId, geometryId);
      }
      else
      {
        // The query has returned no values for the parameter. This usually means that the parameter
        // is not a data parameter. It is most likely "a special parameter" that is based on the
        // given query location, time, level, etc.

        SpecialValueContext ctx{
            wfsQuery, tag, loc, country, gridQuery, output, additionalParameters, tz, pLen};
        set_special_values(ctx, p, rLen, col, rows, lastRow);
      }
    }

    set_origin_time_and_area(wfsQuery, generationId, geometryId);

    return lastRow + 1;
  }
  catch (...)
  {
    throw Fmi::Exception(BCP, "Operation failed!", nullptr);
  }
}

void StoredGridForecastQueryHandler::set_special_values(
    const SpecialValueContext& ctx, int p, uint rLen, uint col, uint rows, uint& lastRow) const
{
  auto& gridQuery = ctx.gridQuery;
  const auto& output = ctx.output;
  const auto& param = gridQuery.mQueryParameterList[p];

  std::string paramValue;
  uint tLen = (uint)gridQuery.mForecastTimeList.size();
  uint t = 0;
  for (auto ft = gridQuery.mForecastTimeList.begin(); ft != gridQuery.mForecastTimeList.end(); ++ft)
  {
    uint row = rows + t;
    lastRow = std::max(row, lastRow);

    Fmi::DateTime utcTime = Fmi::date_time::from_time_t(*ft);
    Fmi::LocalDateTime queryTime(utcTime, ctx.tz);
    // Fmi::LocalDateTime queryTime(Fmi::TimeParser::parse_iso(*ft), tz);
    if (ctx.additionalParameters.getParameterValueByLocation(
            param.mParam, ctx.tag, ctx.loc, ctx.country, param.mPrecision, paramValue))
    {
      output->set(col, row, paramValue);
    }
    else if (ctx.additionalParameters.getParameterValueByLocationAndTime(
                 param.mParam, ctx.tag, ctx.loc, queryTime, ctx.tz, param.mPrecision, paramValue))
    {
      output->set(col, row, paramValue);
    }
    else if (param.mParam == "level")
    {
      output->set(col, row, std::to_string(level_value_at(gridQuery, ctx.pLen, t)));
    }
    else if (param.mParam == "model" || param.mParam == "producer")
    {
      std::string producer;
      if (!find_producer_name(gridQuery, ctx.pLen, t, producer))
        producer = default_producer_name(gridQuery);
      output->set(col, row, producer);
    }
    else if (param.mParam == "origintime")
    {
      std::string origin_time;
      if (!find_origin_time(ctx, t, origin_time))
        origin_time = "Unknown";
      output->set(col, row, origin_time);
    }
    else if (rLen > tLen)
    {
      // It seems that there are more values available for each time step than expected.
      // This usually happens if the requested parameter definition does not contain enough
      // information in order to identify an unique parameter. For example, if the parameter
      // definition does not contain level information then the result is that we get
      // values from several levels.

      output->set(col, row, multi_match_value(param, rLen, *ft));
    }
    else if (!SmartMet::AdditionalParameters::isAdditionalParameter(param.mParam.c_str()))
    {
      // This is a normal data parameter, but the query has not return any values for it.
      output->set(col, row, ctx.wfsQuery.missing_text);
    }

    t++;
  }
}

bool StoredGridForecastQueryHandler::find_producer_name(QueryServer::Query& gridQuery,
                                                        int pLen,
                                                        uint t,
                                                        std::string& name) const
{
  for (int idx = 0; idx < pLen; idx++)
  {
    if (gridQuery.mQueryParameterList[idx].mValueList[t]->mProducerId > 0)
    {
      T::ProducerInfo info;
      if (grid_engine->getProducerInfoById(
              gridQuery.mQueryParameterList[idx].mValueList[t]->mProducerId, info))
      {
        name = info.mName;
        return true;
      }
    }
  }
  return false;
}

std::string StoredGridForecastQueryHandler::default_producer_name(
    QueryServer::Query& gridQuery) const
{
  std::string producer = "Unknown";
  if (gridQuery.mProducerNameList.size() == 1)
  {
    std::vector<std::string> pnameList;
    grid_engine->getProducerNameList(gridQuery.mProducerNameList[0], pnameList);
    if (!pnameList.empty())
      producer = pnameList[0];
  }
  return producer;
}

bool StoredGridForecastQueryHandler::find_origin_time(const SpecialValueContext& ctx,
                                                      uint t,
                                                      std::string& value) const
{
  auto& gridQuery = ctx.gridQuery;
  for (int idx = 0; idx < ctx.pLen; idx++)
  {
    if (gridQuery.mQueryParameterList[idx].mValueList[t]->mGenerationId > 0)
    {
      T::GenerationInfo info;
      if (grid_engine->getGenerationInfoById(
              gridQuery.mQueryParameterList[idx].mValueList[t]->mGenerationId, info))
      {
        Fmi::LocalDateTime origTime(Fmi::TimeParser::parse_iso(info.mAnalysisTime), ctx.tz);
        value = ctx.wfsQuery.time_formatter->format(origTime);
        return true;
      }
    }
  }
  return false;
}

std::string StoredGridForecastQueryHandler::multi_match_value(
    const QueryServer::QueryParameter& param, uint rLen, time_t forecastTime) const
{
  char tmp[10000];
  std::set<std::string> pList;

  for (uint r = 0; r < rLen; r++)
  {
    if (param.mValueList[r]->mForecastTimeUTC == forecastTime)
    {
      std::string producerName;
      T::ProducerInfo producer;
      if (grid_engine->getProducerInfoById(param.mValueList[r]->mProducerId, producer))
        producerName = producer.mName;

      (void)snprintf(tmp,
                     sizeof(tmp),
                     "%s:%d:%d:%d:%d:%s",
                     param.mValueList[r]->mParameterKey.c_str(),
                     (int)param.mValueList[r]->mParameterLevelId,
                     (int)param.mValueList[r]->mParameterLevel,
                     (int)param.mValueList[r]->mForecastType,
                     (int)param.mValueList[r]->mForecastNumber,
                     producerName.c_str());

      if (pList.find(std::string(tmp)) == pList.end())
        pList.insert(std::string(tmp));
    }
  }
  std::string multiMatch = "### MULTI-MATCH ### ";
  for (const auto& p : pList)
    multiMatch += p + " ";

  return multiMatch;
}

void StoredGridForecastQueryHandler::set_origin_time_and_area(Query& wfsQuery,
                                                              T::GenerationId generationId,
                                                              uint geometryId) const
{
  if (generationId > 0)
  {
    T::GenerationInfo info;
    if (grid_engine->getGenerationInfoById(generationId, info))
    {
      wfsQuery.origin_time.reset(new Fmi::DateTime(Fmi::TimeParser::parse_iso(info.mAnalysisTime)));
    }
  }

  if (geometryId > 0)
  {
    T::Coordinate topLeft;
    T::Coordinate topRight;
    T::Coordinate bottomLeft;
    T::Coordinate bottomRight;

    if (Identification::gridDef.getGridLatLonAreaByGeometryId(
            geometryId, topLeft, topRight, bottomLeft, bottomRight))
    {
      wfsQuery.have_model_area = true;
      wfsQuery.top_left.Set(topLeft.x(), topLeft.y());
      wfsQuery.top_right.Set(topRight.x(), topRight.y());
      wfsQuery.bottom_left.Set(bottomLeft.x(), bottomLeft.y());
      wfsQuery.bottom_right.Set(bottomRight.x(), bottomRight.y());
    }
  }
}

namespace
{
// Add the level attributes of a grid query
void add_level_attributes(T::AttributeList& attributeList, const Query& wfsQuery)
{
  if (!wfsQuery.levels.empty())
  {
    std::string levels = toString(wfsQuery.levels, ',');
    attributeList.addAttribute("levels", levels);
  }

  if (strcasecmp(wfsQuery.level_type.c_str(), "pressure") == 0)
  {
    attributeList.addAttribute("levelId", "2");
  }

  if (strcasecmp(wfsQuery.level_type.c_str(), "hybrid") == 0)
  {
    attributeList.addAttribute("levelId", "3");
  }

  if (!wfsQuery.level_heights.empty())
  {
    std::string heights = toString(wfsQuery.level_heights, ',');
    attributeList.addAttribute("heights", heights);
  }

  if (!wfsQuery.level_type.empty())
    attributeList.addAttribute("levelId", wfsQuery.level_type);

}

// Add the time attributes of a grid query
void add_time_attributes(T::AttributeList& attributeList,
                         const TS::TimeSeriesGeneratorOptions& toptions)
{
  attributeList.addAttribute("starttime", to_iso_string(toptions.startTime));

  attributeList.addAttribute("endtime", to_iso_string(toptions.endTime));

  if (toptions.timeSteps)
    attributeList.addAttribute("timesteps", std::to_string(*toptions.timeSteps));

  if (toptions.timeStep)
    attributeList.addAttribute("timestep", std::to_string(*toptions.timeStep));

}
}  // namespace

std::string StoredGridForecastQueryHandler::producer_list(const Query& wfsQuery) const
{
  std::string producerList;
  for (auto & model : wfsQuery.models)
  {
    std::string mappingName = grid_engine->getProducerName(model);

    std::vector<std::string> nameList;
    grid_engine->getProducerNameList(mappingName, nameList);
    for (auto & n : nameList)
    {
      if (!producerList.empty())
        producerList += ",";
      producerList += n;
    }
  }
  return producerList;
}

std::string StoredGridForecastQueryHandler::grid_param_list(const Query& wfsQuery) const
{
  std::string paramList;

  for (auto param = wfsQuery.data_params.begin(); param != wfsQuery.data_params.end(); ++param)
  {
    if (param != wfsQuery.data_params.begin())
      paramList += ",";

    std::string paramName = param->name();
    std::string interpolationMethod;
    auto pos = paramName.find(".raw");
    if (pos != std::string::npos)
    {
      interpolationMethod = std::to_string(T::AreaInterpolationMethod::Linear);
      paramName.erase(pos, 4);
    }

    std::string name = paramName;

    for (auto producerName : wfsQuery.models)
    {
      producerName = grid_engine->getProducerName(producerName);
      Engine::Grid::ParameterDetails_vec parameters;

      std::string key = producerName + ";" + paramName;

      grid_engine->getParameterDetails(producerName, paramName, parameters);

      size_t len = parameters.size();
      if (len > 0 && strcasecmp(parameters[0].mProducerName.c_str(), key.c_str()) != 0)
        name = paramName + ":" + parameters[0].mProducerName + ":" + parameters[0].mGeometryId +
               ":" + parameters[0].mLevelId + ":" + parameters[0].mLevel + ":" +
               parameters[0].mForecastType + ":" + parameters[0].mForecastNumber +
               "::" + interpolationMethod;
      else
        name = paramName;
    }

    paramList += name;
  }

  return paramList;
}

Table_sptr StoredGridForecastQueryHandler::extract_forecast(Query& wfsQuery) const
{
  try
  {
    if (!grid_engine || !grid_engine->isEnabled())
      throw Fmi::Exception(BCP, "The grid-engine is disabled!");

    QueryServer::QueryConfigurator queryConfigurator;

    int debug_level = get_config()->get_debug_level();

    wfsQuery.have_model_area = false;
    Table_sptr output(new Spine::Table);

    // The requested origin time: processGridQuery replaces wfsQuery.origin_time with the
    // analysis time of the generation used
    std::string requestedOriginTime;
    if (wfsQuery.origin_time)
      requestedOriginTime = Fmi::to_iso_string(*wfsQuery.origin_time);

    uint rowCount = 0;
    for (auto tloc = wfsQuery.locations.begin(); tloc != wfsQuery.locations.end(); ++tloc)
    {
      Fmi::check_cancelled();

      T::AttributeList attributeList;

      if (!requestedOriginTime.empty())
        attributeList.addAttribute("analysisTime", requestedOriginTime);

      Spine::LocationPtr loc = tloc->second;
      const std::string place = tloc->second->name;
      const std::string country = geo_engine->countryName(loc->iso2, wfsQuery.language);

      if (debug_level > 0)
        std::cout << "Location: " << loc->name << " in " << country << std::endl;

      attributeList.addAttribute("type",
                                 std::to_string(QueryServer::QueryParameter::Type::PointValues));

      attributeList.addAttribute("locationType",
                                 std::to_string(QueryServer::QueryParameter::LocationType::Point));

      std::vector<std::vector<T::Coordinate>> areaCoordinates;
      std::vector<T::Coordinate> coordinates;
      coordinates.emplace_back(loc->longitude, loc->latitude);
      areaCoordinates.push_back(coordinates);
      std::string coordinateStr = toString(areaCoordinates, ',', ';');
      attributeList.addAttribute("coordinates", coordinateStr);

      if (!wfsQuery.language.empty())
        attributeList.addAttribute("language", wfsQuery.language);

      uint sz = wfsQuery.models.size();
      if (sz > 0)
        attributeList.addAttribute("producer", producer_list(wfsQuery));

      add_level_attributes(attributeList, wfsQuery);

      std::string timezoneName = loc->timezone;
      if (wfsQuery.tz_name != "localtime")
        timezoneName = wfsQuery.tz_name;

      attributeList.addAttribute("timezone", timezoneName);

      add_time_attributes(attributeList, *wfsQuery.toptions);

      std::string paramList = grid_param_list(wfsQuery);

      attributeList.addAttribute("param", paramList);

      QueryServer::Query query;
      // attributeList.print(std::cout,0,0);
      queryConfigurator.configure(query, attributeList);

      // query.print(std::cout,0,0);

      rowCount = processGridQuery(wfsQuery, tloc->first, loc, country, query, output, rowCount);
    }
    /*

        printf("*******************\n");
        auto cols = output->columns();
        auto rows = output->rows();

        for (auto r = rows.begin(); r != rows.end(); ++r)
        {
          for (auto c = cols.begin(); c != cols.end(); ++c)
          {
            std::cout << output->get(*c, *r) << ";";
          }
          std::cout << "\n";
        }
    */
    return output;
  }
  catch (...)
  {
    throw Fmi::Exception(BCP, "Operation failed!", nullptr);
  }
}

void StoredGridForecastQueryHandler::parse_models(const RequestParameterMap& params,
                                                  StoredForecastQueryHandler::Query& dest) const
{
  try
  {
    dest.models.clear();
    params.get<std::string>(P_MODEL, std::back_inserter(dest.models));
  }
  catch (...)
  {
    throw Fmi::Exception(BCP, "Operation failed!", nullptr);
  }
}

void StoredGridForecastQueryHandler::parse_level_heights(const RequestParameterMap& params,
                                                         Query& dest) const
{
  try
  {
    dest.level_heights.clear();
    std::vector<double> heights;
    params.get<double>(P_LEVEL_HEIGHTS, std::back_inserter(heights));
    for (const auto& item : heights)
    {
      auto tmp = static_cast<float>(item);
      if (!dest.level_heights.insert(tmp).second)
      {
        Fmi::Exception exception(BCP, "Duplicate geometric height!");
        exception.addParameter("height", std::to_string(tmp));
        exception.addParameter(WFS_EXCEPTION_CODE, WFS_OPERATION_PARSING_FAILED);
        throw exception;
      }
    }
  }
  catch (...)
  {
    throw Fmi::Exception(BCP, "Geometric height parsing failed!", nullptr);
  }
}

void StoredGridForecastQueryHandler::parse_levels(const RequestParameterMap& params,
                                                  Query& dest) const
{
  try
  {
    dest.levels.clear();

    dest.level_type = params.get_single<std::string>(P_LEVEL_TYPE);

    std::vector<int64_t> levels;
    params.get<int64_t>(P_LEVEL, std::back_inserter(levels));
    for (long & level : levels)
    {
      int tmp = cast_int_type<int>(level);
      if (!dest.levels.insert(tmp).second)
      {
        Fmi::Exception exception(BCP, "Duplicate level!");
        exception.addParameter("level", std::to_string(tmp));
        exception.addParameter(WFS_EXCEPTION_CODE, WFS_OPERATION_PARSING_FAILED);
        throw exception;
      }
    }
  }
  catch (...)
  {
    throw Fmi::Exception(BCP, "Operation failed!", nullptr);
  }
}

void StoredGridForecastQueryHandler::parse_times(const RequestParameterMap& param,
                                                 Query& dest) const
{
  try
  {
    dest.toptions = get_time_generator_options(param);

    if (param.count(P_ORIGIN_TIME) > 0)
      dest.origin_time.reset(new Fmi::DateTime(param.get_single<Fmi::DateTime>(P_ORIGIN_TIME)));
  }
  catch (...)
  {
    throw Fmi::Exception(BCP, "Operation failed!", nullptr);
  }
}

void StoredGridForecastQueryHandler::parse_params(const RequestParameterMap& param,
                                                  Query& dest) const
{
  try
  {
    using Spine::Parameter;
    using TimeSeries::ParameterFactory;

    dest.data_params = common_params;

    std::vector<std::string> names;
    param.get<std::string>(P_PARAM, std::back_inserter(names));
    for (auto & name : names)
    {
      std::size_t ind = dest.data_params.size();
      FmiParameterName number = kFmiBadParameter;
      dest.data_params.emplace_back(name, Parameter::Type::Data, number);

      if (dest.first_data_ind == 0)
        dest.first_data_ind = ind;

      dest.last_data_ind = ind;
    }
  }
  catch (...)
  {
    throw Fmi::Exception(BCP, "Operation failed!", nullptr);
  }
}

}  // namespace WFS
}  // namespace Plugin
}  // namespace SmartMet

namespace
{
using namespace SmartMet::Plugin::WFS;

std::shared_ptr<SmartMet::Plugin::WFS::StoredQueryHandlerBase> wfs_grid_forecast_handler_create(
    SmartMet::Spine::Reactor* reactor,
    const std::shared_ptr<StoredQueryConfig>& config,
    PluginImpl& plugin_impl,
    const std::optional<std::string>& template_file_name)
{
  try
  {
    auto* qh = new StoredGridForecastQueryHandler(reactor, config, plugin_impl, template_file_name);
    std::shared_ptr<SmartMet::Plugin::WFS::StoredQueryHandlerBase> result(qh);
    return result;
  }
  catch (...)
  {
    throw Fmi::Exception(BCP, "Operation failed!", nullptr);
  }
}
}  // namespace

SmartMet::Plugin::WFS::StoredQueryHandlerFactoryDef wfs_grid_forecast_handler_factory(
    &wfs_grid_forecast_handler_create);

/**

 @page WFS_SQ_GRID_FORECAST_QUERY_HANDLER Stored Query handler for querying weather forecast data

 @section WFS_SQ_GRID_FORECAST_QUERY_HANDLER_INTRO Introduction

 This stored query handler provides support of querying weather forecast data from
 <a href="../../../engines/querydata/index.html">Querydata</a>

 <table border="1">
 <tr>
 <td>Implementation</td>
 <td>SmartMet::Plugin::WFS::StoredGridForecastQueryHandler</td>
 </tr>
 <tr>
 <td>constructor name (for stored query configuration)</td>
 <td>@b wfs_forecast_handler_factory</td>
 </table>

 @section WFS_SQ_GRID_FORECAST_QUERY_HANDLER_PARAMS Query handler built-in parameters

 The following stored query handler parameter groups are being used by this stored query handler:
 - @ref WFS_SQ_LOCATION_PARAMS
 - @ref WFS_SQ_TIME_PARAMS
 - @ref WFS_SQ_TIME_ZONE

 Additionally to parameters from these groups the following parameters are also in use

 <table border="1">

 <tr>
 <th>Entry name</th>
 <th>Type</th>
 <th>Data type</th>
 <th>Description</th>
 </tr>

 <tr>
 <td>model</td>
 <td>@ref WFS_CFG_ARRAY_PARAM_TMPL</td>
 <td>string</td>
 <td>Specifies weather models to use. Specifying an empty array allows to use all models
 available to Querydata</td>
 </tr>

 <tr>
 <td>originTime</td>
 <td>@ref WFS_CFG_SCALAR_PARAM_TMPL</td>
 <td>time</td>
 <td>Specifies origin time of weather models to use when specified. May be omitted in query.
 All available origin time values are acceptable when omitted</td>
 </tr>

 <tr>
 <td>level</td>
 <td>@ref WFS_CFG_ARRAY_PARAM_TMPL</td>
 <td>integer</td>
 <td>Model levels to query.</td>
 </tr>

 <tr>
 <td>levelHeights</td>
 <td>@ref WFS_CFG_ARRAY_PARAM_TMPL</td>
 <td>doulbeList</td>
 <td>Arbitrary level heighs to query.</td>
 </tr>

 <tr>
 <td>levelType</td>
 <td>@ref WFS_CFG_SCALAR_PARAM_TMPL</td>
 <td>string</td>
 <td>Specifies model level typo to use/td>
 </tr>

 <tr>
 <td>findNearestValid</td>
 <td>@ref WFS_CFG_SCALAR_PARAM_TMPL</td>
 <td>integer</td>
 <td>Specifying non zero value causes look-up of nearest point from model</td>
 </tr>

 <tr>
 <td>locale</td>
 <td>@ref WFS_CFG_SCALAR_PARAM_TMPL</td>
 <td>string</td>
 <td>Specifies locale to use (for example @b fi_FI.utf8 )</td>
 </tr>

 <tr>
 <td>missingText</td>
 <td>@ref WFS_CFG_SCALAR_PARAM_TMPL</td>
 <td>string</td>
 <td>Specifies text to use for missing values</td>
 </tr>

 <tr>
 <td>crs</td>
 <td>@ref WFS_CFG_SCALAR_PARAM_TMPL</td>
 <td>string</td>
 <td>Specifies coordinate projection to use</td>
 </tr>

 </table>

 @section WFS_SQ_GENERIC_OBS_EXTRA_CFG_PARAM Additional parameters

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
 <td>max_np_distance</td>
 <td>double</td>
 <td>optional</td>
 <td>Specifies maximal distance (meters) for looking up nearest valid point. Only matters if
 query handler parameter @b findNearestValid is non zero.</td>
 </tr>

 <tr>
 <td>separateGroups</td>
 <td>boolean</td>
 <td>optional (default false)</td>
 <td>Specifying @b true causes separate response group to be generated for each site/td>
 </tr>

 </table>


 */
