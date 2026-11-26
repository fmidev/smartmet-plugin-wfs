#include "stored_queries/StoredForecastQueryHandler.h"
#include "Config.h"
#include "FeatureID.h"
#include "PluginImpl.h"
#include "QueryBase.h"
#include "StoredQuery.h"
#include "StoredQueryHandlerFactories.h"
#include "StoredQueryHandlerFactoryDef.h"
#include "StoredQueryParamRegistry.h"
#include "SupportsExtraHandlerParams.h"
#include "WfsConvenience.h"
#include "WfsException.h"
#include <boost/format.hpp>
#include <ctpp2/CDT.hpp>
#include <engines/geonames/Engine.h>
#include <engines/querydata/Engine.h>
#include <engines/querydata/MetaQueryOptions.h>
#include <engines/querydata/ParameterOptions.h>
#include <engines/querydata/Q.h>
#include <macgyver/Cancellation.h>
#include <macgyver/Exception.h>
#include <macgyver/StringConversion.h>
#include <macgyver/TimeFormatter.h>
#include <macgyver/TimeParser.h>
#include <macgyver/TimeZones.h>
#include <macgyver/TypeName.h>
#include <macgyver/ValueFormatter.h>
#include <newbase/NFmiArea.h>
#include <newbase/NFmiLevelType.h>
#include <newbase/NFmiMetTime.h>
#include <newbase/NFmiParameterName.h>
#include <newbase/NFmiPoint.h>
#include <spine/Table.h>
#include <timeseries/ParameterFactory.h>
#include <timeseries/TimeSeries.h>
#include <timeseries/TimeSeriesGenerator.h>
#include <timeseries/TimeSeriesGeneratorOptions.h>
#include <timeseries/TimeSeriesOutput.h>
#include <algorithm>
#include <cstdint>
#include <iostream>
#include <locale>
#include <map>
#include <memory>
#include <sstream>
#include <utility>

namespace SmartMet::Spine
{
class Reactor;
}  // namespace SmartMet::Spine

namespace bw = SmartMet::Plugin::WFS;
using namespace SmartMet::Spine;

using boost::format;
using boost::str;

const char* bw::StoredForecastQueryHandler::P_MODEL = "model";
const char* bw::StoredForecastQueryHandler::P_ORIGIN_TIME = "originTime";
const char* bw::StoredForecastQueryHandler::P_LEVEL_HEIGHTS = "levelHeights";
const char* bw::StoredForecastQueryHandler::P_LEVEL = "level";
const char* bw::StoredForecastQueryHandler::P_LEVEL_TYPE = "levelType";
const char* bw::StoredForecastQueryHandler::P_PARAM = "param";
const char* bw::StoredForecastQueryHandler::P_FIND_NEAREST_VALID = "findNearestValid";
const char* bw::StoredForecastQueryHandler::P_LOCALE = "locale";
const char* bw::StoredForecastQueryHandler::P_MISSING_TEXT = "missingText";
const char* bw::StoredForecastQueryHandler::P_CRS = "crs";

bw::StoredForecastQueryHandler::StoredForecastQueryHandler(
    SmartMet::Spine::Reactor* reactor,
    const bw::StoredQueryConfig::Ptr& config,
    PluginImpl& plugin_data,
    const std::optional<std::string>& template_file_name)

    : bw::StoredQueryParamRegistry(config),
      bw::SupportsExtraHandlerParams(config, false),
      bw::RequiresGeoEngine(reactor),
      bw::RequiresQEngine(reactor),
      bw::StoredQueryHandlerBase(reactor, config, plugin_data, template_file_name),
      bw::SupportsLocationParameters(
          reactor,
          config,
          SUPPORT_KEYWORDS | INCLUDE_GEOIDS | INCLUDE_FMISIDS | INCLUDE_WMOS | INCLUDE_LPNNS),
      bw::SupportsMeteoParameterOptions(config),
      bw::SupportsTimeParameters(config),
      bw::SupportsTimeZone(reactor, config),

      ind_geoid(
          SmartMet::add_param(common_params, "geoid", Parameter::Type::DataIndependent, kFmiGEOID)),
      ind_epoch(
          SmartMet::add_param(common_params, "time", Parameter::Type::DataIndependent, kFmiTime)),
      ind_place(
          SmartMet::add_param(common_params, "name", Parameter::Type::DataIndependent, kFmiName)),
      ind_lat(SmartMet::add_param(
          common_params, "latitude", Parameter::Type::DataIndependent, kFmiLatitude)),
      ind_lon(SmartMet::add_param(
          common_params, "longitude", Parameter::Type::DataIndependent, kFmiLongitude)),
      ind_elev(SmartMet::add_param(
          common_params, "elevation", Parameter::Type::DataIndependent, kFmiElevation)),
      ind_level(
          SmartMet::add_param(common_params, "level", Parameter::Type::DataIndependent, kFmiLevel)),
      ind_region(SmartMet::add_param(
          common_params, "region", Parameter::Type::DataIndependent, kFmiRegion)),
      ind_country(SmartMet::add_param(
          common_params, "country", Parameter::Type::DataIndependent, kFmiCountry)),
      ind_country_iso(
          SmartMet::add_param(common_params, "iso2", Parameter::Type::DataIndependent, kFmiISO2)),
      ind_localtz(SmartMet::add_param(
          common_params, "localtz", Parameter::Type::DataIndependent, kFmiLocalTZ))
{
  try
  {
    register_array_param<std::string>(
        P_MODEL,
        "An array of weather models (see QEngine configuration) that can be used in the query."
        " An empty array means that all the available weather models can be used."
        );

    register_scalar_param<Fmi::DateTime>(
        P_ORIGIN_TIME,
        "The origin time of the weather models that should be used. This might"
        " be omitted in the query.",
        false
        );

    register_array_param<double>(
        P_LEVEL_HEIGHTS,
        "",
        0,
        99);

    register_array_param<int64_t>(
        P_LEVEL,
        "An array of geometric heights (GeomHeight) above the topography of model. An empty array"
        " means that all the levels can be used. The parameter is usable only with hybrid data and"
        " interpolated data values will be returned if exact match is not found. The use of parameter"
        " also require that the dataset contains e.g. GeomHeight data and it is not allowed to use"
        " with the level parameter at the same time.",
        0,
        99);

    register_scalar_param<std::string>(
        P_LEVEL_TYPE,
        "The level type that can be used in the query."
        );

    register_array_param<std::string>(
        P_PARAM,
        "An array of fields which values should be returned in the response.",
        1,
        99);

    register_scalar_param<int64_t>(
        P_FIND_NEAREST_VALID,
        "A non zero value of this parameters causes look-up of the nearest point from the model."
        );

    register_scalar_param<std::string>(
        P_LOCALE,
        "Locale to use in response"
        );

    register_scalar_param<std::string>(
        P_MISSING_TEXT,
        "The value that is returned when the value of the requested field is missing."
        );

    register_scalar_param<std::string>(
        P_CRS,
        "The coordinate projection used in the response."
        );

    max_np_distance = config->get_optional_config_param<double>("maxNpDistance", -1.0);
    separate_groups = config->get_optional_config_param<bool>("separateGroups", false);
  }
  catch (...)
  {
    throw Fmi::Exception::Trace(BCP, "Operation failed!");
  }
}

bw::StoredForecastQueryHandler::~StoredForecastQueryHandler() = default;

std::string bw::StoredForecastQueryHandler::get_handler_description() const
{
    return "Forecast data (general)";
}

void bw::StoredForecastQueryHandler::query(const StoredQuery& stored_query,
                                           const std::string& language,
                                           const std::optional<std::string>&  /*hostname*/,
                                           std::ostream& output) const
{
  try
  {
    using namespace SmartMet;
    using namespace SmartMet::Plugin::WFS;

    int debug_level = get_config()->get_debug_level();
    if (debug_level > 0)
      stored_query.dump_query_info(std::cout);

    bw::StoredForecastQueryHandler::Query query(get_config());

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
        for (const auto& geo_id : geo_id_set)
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

        hash["fmi_apikey"] = bw::QueryBase::FMI_APIKEY_SUBST;
        hash["fmi_apikey_prefix"] = bw::QueryBase::FMI_APIKEY_PREFIX_SUBST;
        hash["hostname"] = QueryBase::HOSTNAME_SUBST;
        hash["protocol"] = QueryBase::PROTOCOL_SUBST;
        hash["srsName"] = proj_uri;
        hash["srsDim"] = show_height ? 3 : 2;
        hash["srsEpochName"] = proj_epoch_uri;
        hash["srsEpochDim"] = show_height ? 4 : 3;

        int sq_id = stored_query.get_query_id();
        // The stations are in the geoids of the groups too: left in the feature id they
        // would be queried twice
        const char* location_params[] = {
            P_PLACES, P_LATLONS, P_GEOIDS, P_KEYWORD, P_FMISIDS, P_WMOS, P_LPNNS};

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

        format_output(hash, output, stored_query.get_use_debug_format());
      }
      catch (...)
      {
        throw Fmi::Exception::Trace(BCP, "Operation parsing failed!")
            .addParameter(WFS_EXCEPTION_CODE, WFS_OPERATION_PARSING_FAILED);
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
    throw Fmi::Exception::Trace(BCP, "Operation failed!");
  }
}

void bw::StoredForecastQueryHandler::set_group_data(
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

void bw::StoredForecastQueryHandler::set_group_info(CTPP::CDT& group,
                                                    const Query& query,
                                                    FeatureID& feature_id) const
{
  if (query.origin_time)
  {
    const std::string origin_time_str =
        Fmi::to_iso_extended_string(*query.origin_time) + "Z";
    group["dataOriginTime"] = origin_time_str;
  }

  if (query.modification_time != Fmi::DateTime::NOT_A_DATE_TIME)
  {
    const std::string modification_time_str =
        Fmi::to_iso_extended_string(query.modification_time) + "Z";
    group["resultTime"] = modification_time_str;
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

Fmi::TimeZonePtr bw::StoredForecastQueryHandler::set_station_info(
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

Fmi::DateTime bw::StoredForecastQueryHandler::set_row_data(CTPP::CDT& row_data,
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

namespace
{
using ForecastQuery = bw::StoredForecastQueryHandler::Query;

// Set the corner points of the model area (if the data has an area)
void set_model_area(ForecastQuery& query, SmartMet::Engine::Querydata::QImpl& q)
{
  query.have_model_area = false;

  if (q.isArea())
  {
    const NFmiArea& area = q.area();
    query.have_model_area = true;
    query.top_left = area.TopLeftLatLon();
    query.top_right = area.TopRightLatLon();
    query.bottom_left = area.BottomLeftLatLon();
    query.bottom_right = area.BottomRightLatLon();
  }
}

// Print the generated times (for debugging)
void print_generated_times(const TS::TimeSeriesGenerator::LocalTimeList& tlist)
{
  std::cout << __FILE__ << "#" << __LINE__ << ": generated times:";
  for (const auto& t : tlist)
  {
    std::cout << " '" << t << "'";
  }
  std::cout << std::endl;
}

// Check that the requested levels or heights are supported
void check_level_options(const ForecastQuery& query, SmartMet::Engine::Querydata::QImpl& q)
{
  if (not query.level_heights.empty() and q.levelType() != FmiLevelType::kFmiHybridLevel)
  {
    Fmi::Exception exception(BCP,
                             "Only hybrid data supports data fetching from an arbitrary height.");
    exception.addParameter(WFS_EXCEPTION_CODE, WFS_OPERATION_PROCESSING_FAILED);
    throw exception.disableStackTrace();
  }

  if (not query.levels.empty() and not query.level_heights.empty())
  {
    Fmi::Exception exception(BCP,
                             "Fetching data from a level and an arbitrary height is not "
                             "supported in a same request.");
    exception.addParameter(WFS_EXCEPTION_CODE, WFS_OPERATION_PROCESSING_FAILED);
    throw exception.disableStackTrace();
  }
}

// The common data for setting the values of the result rows of one location
struct RowContext
{
  const ForecastQuery& query;
  const std::map<std::string, int>& param_precision_map;
  const SmartMet::Engine::Querydata::Producer& producer;
  const SmartMet::Spine::Location& loc;
  const std::string& country;
  const std::string& place;
  const std::string& zone;
  SmartMet::Spine::Table& table;
  std::ostringstream& ss;
};

// Set the parameter values of a result row, 'get_value' gets the value for the options
template <typename ValueGetter>
void set_row_values(const RowContext& ctx, int row, ValueGetter get_value)
{
  using SmartMet::Spine::Parameter;

  const ForecastQuery& query = ctx.query;

  int column = 0;
  for (const Parameter& param : query.data_params)
  {
    int prec = ctx.param_precision_map.at(param.name());

    const std::string timestring;

    SmartMet::Engine::Querydata::ParameterOptions qengine_param(param,
                                                                ctx.producer,
                                                                ctx.loc,
                                                                ctx.country,
                                                                ctx.place,
                                                                *query.time_formatter,
                                                                timestring,
                                                                query.language,
                                                                *query.output_locale,
                                                                ctx.zone,
                                                                query.find_nearest_valid_point,
                                                                query.max_np_distance / 1000.0,
                                                                query.lastpoint);
    TS::Value val = get_value(qengine_param);

    ctx.ss.str("");
    TS::OStreamVisitor osv(ctx.ss, *query.value_formatter, prec);
    val.apply_visitor(osv);

    ctx.table.set(column, row, ctx.ss.str());

    ++column;
  }
}

// Set the result rows of one location for all requested heights or levels and times. Returns
// the index of the next row.
int set_location_rows(const RowContext& ctx,
                      int row,
                      SmartMet::Engine::Querydata::QImpl& q,
                      const TS::TimeSeriesGenerator::LocalTimeList& tlist)
{
  const ForecastQuery& query = ctx.query;

  for (const auto& level_height : query.level_heights)
  {
    for (const Fmi::LocalDateTime& dt : tlist)
    {
      set_row_values(ctx,
                     row,
                     [&](const SmartMet::Engine::Querydata::ParameterOptions& qengine_param)
                     { return q.valueAtHeight(qengine_param, dt, level_height); });
      ++row;
    }
  }

  for (q.resetLevel(); q.nextLevel() and query.level_heights.empty();)
  {
    if (query.levels.empty() || query.levels.count(static_cast<int>(q.levelValue())) > 0)
    {
      for (const Fmi::LocalDateTime& d : tlist)
      {
        set_row_values(ctx,
                       row,
                       [&](const SmartMet::Engine::Querydata::ParameterOptions& qengine_param)
                       { return q.value(qengine_param, d); });
        ++row;
      }
    }
  }
  return row;
}
}  // namespace

std::map<std::string, int> bw::StoredForecastQueryHandler::get_param_precisions(
    const std::string& producer,
    const Fmi::DateTime& origin_time,
    const std::vector<SmartMet::Spine::Parameter>& data_params) const
{
  const int default_prec = 6;
  const auto param_map = get_model_parameters(producer, origin_time);
  std::map<std::string, int> param_precision_map;
  for (const SmartMet::Spine::Parameter& param : data_params)
  {
    const std::string& name = param.name();
    auto pos = param_map.find(Fmi::ascii_tolower_copy(name));
    if (pos == param_map.end())
    {
      param_precision_map[name] = default_prec;
    }
    else
    {
      param_precision_map[name] = pos->second.precision;
    }

    if (have_meteo_param_options(name))
    {
      param_precision_map[name] = get_meteo_parameter_options(name)->precision;
    }
  }
  return param_precision_map;
}

std::shared_ptr<SmartMet::Spine::Table> bw::StoredForecastQueryHandler::extract_forecast(
    Query& query) const
{
  try
  {
    using namespace SmartMet;

    int debug_level = get_config()->get_debug_level();

    std::shared_ptr<SmartMet::Spine::Table> ennusteet(new SmartMet::Spine::Table);

#ifdef ENABLE_MODEL_PATH
    std::optional<std::string> model_path;
#endif

    std::string language = Fmi::ascii_tolower_copy(query.language);
    SupportsLocationParameters::engOrFinToEnOrFi(language);

    decltype(query.origin_time) origin_time;
    if (query.origin_time)
    {
      origin_time.reset(new Fmi::DateTime(*query.origin_time));
    }

    int row = 0;
    for (const auto& tloc : query.locations)
    {
      Fmi::check_cancelled();

      SmartMet::Spine::LocationPtr loc = tloc.second;
      const std::string place = tloc.second->name;
      const std::string country = geo_engine->countryName(loc->iso2, language);
      if (debug_level > 0)
      {
        std::cout << "Location: " << loc->name << " in " << country << std::endl;
      }

      SmartMet::Engine::Querydata::Producer producer = select_producer(*loc, query);

      if (debug_level > 0)
      {
        std::cout << "Selected producer: " << producer << std::endl;
      }

      auto q = (origin_time ? q_engine->get(producer, *origin_time) : q_engine->get(producer));
      query.modification_time = q->modificationTime();

// FIXME: try to use the same model instead of searching model again
#ifdef ENABLE_MODEL_PATH
      if (model_path and q->path().string() != *model_path)
      {
        Fmi::Exception exception(BCP, "Weather model mixing is not allowed!");
        exception.addParameter(WFS_EXCEPTION_CODE, WFS_OPERATION_PROCESSING_FAILED);
        exception.addParameter("Config name", configName);
        throw exception.disableStackTrace();
      }

      model_path = q->path().string();
#endif

      if (not query.origin_time)
      {
        // With multifile data q_engine->get() origintime must not be set/locked

        query.origin_time.reset(new Fmi::DateTime(q->originTime()));

        if (not q_engine->getProducerConfig(producer).ismultifile)
        {
          origin_time.reset(new Fmi::DateTime(*query.origin_time));
        }
      }

      set_model_area(query, *q);

      if (debug_level > 0 and not query.have_model_area)
      {
        std::ostringstream msg;
        msg << METHOD_NAME << ": WARNING: model area not available";
#ifdef ENABLE_MODEL_PATH
        if (model_path)
          msg << " for " << *model_path;
#endif
        msg << '\n';
        std::cout << msg.str() << std::flush;
      }

      // The nearest valid point search is now handled internally by the engine
      // when maxDist > 0 in ParameterOptions

      if (debug_level > 0)
      {
        std::cout << "Producer : " << producer << std::endl;
#ifdef ENABLE_MODEL_PATH
        std::cout << "Selected model: " << q->path() << std::endl;
#endif
      }

      query.producer_name = producer;
#ifdef ENABLE_MODEL_PATH
      query.model_path = q->path().string();
#endif

      const std::string zone = "UTC";

      query.toptions->setDataTimes(q->validTimes(), q->isClimatology());
      if (debug_level > 2)
      {
        std::cout << *query.toptions << "\n";
      }

      auto tz = geo_engine->getTimeZones().time_zone_from_string(zone);
      auto tlist = TS::TimeSeriesGenerator::generate(
          *query.toptions, tz, get_plugin_impl().get_config().getMaxTimes());

      if (debug_level > 2)
        print_generated_times(tlist);

      const std::map<std::string, int> param_precision_map =
          get_param_precisions(producer, q->originTime(), query.data_params);

      check_level_options(query, *q);

      /*
      if (query.levels.empty() and query.level_heights.empty())
      {
        Fmi::Exception exception(BCP, "No level selected.");
        exception.addParameter(WFS_EXCEPTION_CODE, WFS_OPERATION_PROCESSING_FAILED);
        throw exception;
      }
      */

      // Fetch data from an arbitrary height.
      std::ostringstream ss;
      const RowContext ctx{
          query, param_precision_map, producer, *loc, country, place, zone, *ennusteet, ss};

      row = set_location_rows(ctx, row, *q, tlist);
    }

    return ennusteet;
  }
  catch (...)
  {
    throw Fmi::Exception::Trace(BCP, "Operation failed!");
  }
}

SmartMet::Engine::Querydata::Producer bw::StoredForecastQueryHandler::select_producer(
    const SmartMet::Spine::Location& location, const Query& query) const
{
  try
  {
    SmartMet::Engine::Querydata::Producer producer;

    const bool use_data_specific_max_distance = false;
    if (query.models.empty())
    {
      // Querydata is using kilometers and WFS meters for a distance.
      producer = q_engine->find(location.longitude,
                                location.latitude,
                                query.max_distance / 1000.0,
                                use_data_specific_max_distance,
                                query.level_type);
    }
    else
    {
      producer = q_engine->find(query.models,
                                location.longitude,
                                location.latitude,
                                query.max_distance / 1000.0,
                                use_data_specific_max_distance,
                                query.level_type);
    }

    if (producer.empty())
    {
      throw Fmi::Exception(BCP, "No data available for '" + location.name + "'!")
          .addParameter(WFS_EXCEPTION_CODE, WFS_OPERATION_PROCESSING_FAILED)
          .disableLogging();
    }

    return producer;
  }
  catch (...)
  {
    throw Fmi::Exception::Trace(BCP, "Operation failed!");
  }
}

void bw::StoredForecastQueryHandler::parse_models(const RequestParameterMap& params,
                                                  StoredForecastQueryHandler::Query& dest) const
{
  try
  {
    dest.models.clear();
    params.get<std::string>(P_MODEL, std::back_inserter(dest.models));
  }
  catch (...)
  {
    throw Fmi::Exception::Trace(BCP, "Operation failed!");
  }
}

void bw::StoredForecastQueryHandler::parse_level_heights(const RequestParameterMap& params,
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
        Fmi::Exception exception(BCP, "Duplicate geometric height '" + std::to_string(tmp) + "'!");
        exception.addParameter(WFS_EXCEPTION_CODE, WFS_OPERATION_PARSING_FAILED);
        throw exception;
      }
    }
  }
  catch (...)
  {
    throw Fmi::Exception::Trace(BCP, "Geometric height parsing failed!");
  }
}
void bw::StoredForecastQueryHandler::parse_levels(const RequestParameterMap& params,
                                                  Query& dest) const
{
  try
  {
    dest.levels.clear();

    dest.level_type = params.get_single<std::string>(P_LEVEL_TYPE);

    std::vector<int64_t> levels;
    params.get<int64_t>(P_LEVEL, std::back_inserter(levels));
    for (int64_t level : levels)
    {
      int tmp = cast_int_type<int>(level);
      if (!dest.levels.insert(tmp).second)
      {
        Fmi::Exception exception(BCP, "Duplicate level '" + std::to_string(tmp) + "'!");
        exception.addParameter(WFS_EXCEPTION_CODE, WFS_OPERATION_PARSING_FAILED);
        throw exception;
      }
    }
  }
  catch (...)
  {
    throw Fmi::Exception::Trace(BCP, "Operation failed!");
  }
}

void bw::StoredForecastQueryHandler::parse_times(const RequestParameterMap& param,
                                                 Query& dest) const
{
  try
  {
    dest.toptions = get_time_generator_options(param);

    // std::optional + gcc-4.4.X käytäytyy huonosti
    if (param.count(P_ORIGIN_TIME) > 0)
      dest.origin_time.reset(new Fmi::DateTime(param.get_single<Fmi::DateTime>(P_ORIGIN_TIME)));
  }
  catch (...)
  {
    throw Fmi::Exception::Trace(BCP, "Operation failed!");
  }
}

void bw::StoredForecastQueryHandler::parse_params(const RequestParameterMap& param,
                                                  Query& dest) const
{
  try
  {
    using SmartMet::Spine::Parameter;
    using SmartMet::TimeSeries::ParameterFactory;

    dest.data_params = common_params;

    std::vector<std::string> names;
    param.get<std::string>(P_PARAM, std::back_inserter(names));
    for (const std::string& name : names)
    {
      std::size_t ind = dest.data_params.size();
      auto p = ParameterFactory::instance().parse(name);
      dest.data_params.push_back(p);

      if (dest.first_data_ind == 0)
        dest.first_data_ind = ind;
      dest.last_data_ind = ind;
    }
  }
  catch (...)
  {
    throw Fmi::Exception::Trace(BCP, "Operation failed!");
  }
}

std::map<std::string, SmartMet::Engine::Querydata::ModelParameter>
bw::StoredForecastQueryHandler::get_model_parameters(const std::string& producer,
                                                     const Fmi::DateTime& origin_time) const
{
  try
  {
    using SmartMet::Engine::Querydata::MetaData;
    using SmartMet::Engine::Querydata::MetaQueryOptions;

    MetaQueryOptions qopt;
    qopt.setProducer(producer);
    qopt.setOriginTime(origin_time);
    std::list<MetaData> meta_info = q_engine->getEngineMetadata(qopt);
    std::map<std::string, SmartMet::Engine::Querydata::ModelParameter> result;
    for (const auto& item : meta_info)
    {
      // std::cout << "### " << item.producer << std::endl;
      for (const auto& param : item.parameters)
      {
        // std::cout << "=== " << param.name << " : " << param.precision << " : "
        //          << param.description << std::endl;
        result.insert(std::make_pair(Fmi::ascii_tolower_copy(param.name), param));
      }
    }

    return result;
  }
  catch (...)
  {
    throw Fmi::Exception::Trace(BCP, "Operation failed!");
  }
}

bw::StoredForecastQueryHandler::Query::Query(const std::shared_ptr<const StoredQueryConfig>& config)
    : max_distance(20000.0),
      missing_text("nan"),
      language("lan"),
      find_nearest_valid_point(false),
      value_formatter(new Fmi::ValueFormatter(Fmi::ValueFormatterParam())),
      have_model_area(false),
      top_left(NFmiPoint::gMissingLatlon),
      top_right(NFmiPoint::gMissingLatlon),
      bottom_left(NFmiPoint::gMissingLatlon),
      bottom_right(NFmiPoint::gMissingLatlon),
      first_data_ind(0),
      last_data_ind(0)
{
  try
  {
    output_locale = config->get_locale();
    time_formatter.reset(Fmi::TimeFormatter::create("iso"));
    value_formatter->setMissingText(missing_text);
  }
  catch (...)
  {
    throw Fmi::Exception::Trace(BCP, "Operation failed!");
  }
}

bw::StoredForecastQueryHandler::Query::~Query() = default;

void bw::StoredForecastQueryHandler::Query::set_locale(const std::string& locale_name)
{
  try
  {
    try
    {
      output_locale = std::make_shared<std::locale>(locale_name.c_str());
    }
    catch (...)
    {
      Fmi::Exception exception(BCP, "Failed to set locale '" + locale_name + "'!", nullptr);
      if (exception.getExceptionByParameterName(WFS_EXCEPTION_CODE) == nullptr)
        exception.addParameter(WFS_EXCEPTION_CODE, WFS_OPERATION_PROCESSING_FAILED);
      throw exception.disableStackTrace();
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

std::shared_ptr<SmartMet::Plugin::WFS::StoredQueryHandlerBase> wfs_forecast_handler_create(
    SmartMet::Spine::Reactor* reactor,
    const StoredQueryConfig::Ptr& config,
    PluginImpl& plugin_impl,
    const std::optional<std::string>& template_file_name)
{
  try
  {
    auto* qh = new StoredForecastQueryHandler(reactor, config, plugin_impl, template_file_name);
    std::shared_ptr<SmartMet::Plugin::WFS::StoredQueryHandlerBase> result(qh);
    return result;
  }
  catch (...)
  {
    throw Fmi::Exception::Trace(BCP, "Operation failed!");
  }
}
}  // namespace

SmartMet::Plugin::WFS::StoredQueryHandlerFactoryDef wfs_forecast_handler_factory(
    &wfs_forecast_handler_create);

/**

@page WFS_SQ_FORECAST_QUERY_HANDLER Stored Query handler for querying weather forecast data

@section WFS_SQ_FORECAST_QUERY_HANDLER_INTRO Introduction

This stored query handler provides support of querying weather forecast data from
<a href="../../../engines/querydata/index.html">Querydata</a>

<table border="1">
  <tr>
    <td>Implementation</td>
    <td>SmartMet::Plugin::WFS::StoredForecastQueryHandler</td>
  </tr>
  <tr>
    <td>constructor name (for stored query configuration)</td>
    <td>@b wfs_forecast_handler_factory</td>
</table>

@section WFS_SQ_FORECAST_QUERY_HANDLER_PARAMS Query handler built-in parameters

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
