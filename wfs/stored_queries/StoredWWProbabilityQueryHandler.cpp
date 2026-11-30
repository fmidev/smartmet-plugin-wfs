#include "stored_queries/StoredWWProbabilityQueryHandler.h"
#include "Config.h"
#include "PluginImpl.h"
#include "QueryBase.h"
#include "RequestParameterMap.h"
#include "StoredQuery.h"
#include "StoredQueryHandlerFactories.h"
#include "StoredQueryHandlerFactoryDef.h"
#include "StoredQueryParamRegistry.h"
#include "SupportsExtraHandlerParams.h"
#include "WfsException.h"
#include <boost/range/adaptor/map.hpp>
#include <boost/range/algorithm/copy.hpp>
#include <ctpp2/CDT.hpp>
#include <engines/geonames/Engine.h>
#include <engines/querydata/Engine.h>
#include <engines/querydata/ParameterOptions.h>
#include <gis/OGR.h>
#include <macgyver/Exception.h>
#include <macgyver/LocalDateTime.h>
#include <macgyver/TimeFormatter.h>
#include <macgyver/TimeZones.h>
#include <newbase/NFmiGlobals.h>
#include <newbase/NFmiMetTime.h>
#include <newbase/NFmiPoint.h>
#include <spine/CRSRegistry.h>
#include <spine/Parameter.h>
#include <timeseries/TimeSeries.h>
#include <cpl_error.h>
#include <cstdint>
#include <iomanip>
#include <iostream>
#include <iterator>
#include <locale>
#include <ogr_geometry.h>
#include <set>
#include <sstream>
#include <utility>
#include <variant>

namespace SmartMet::Spine
{
class Reactor;
}  // namespace SmartMet::Spine
namespace SmartMet::TimeSeries
{
struct TimeSeriesGeneratorOptions;
}  // namespace SmartMet::TimeSeries

namespace
{
const char* P_FIND_NEAREST_VALID = "findNearestValid";
const char* P_LOCALE = "locale";
const char* P_MISSING_TEXT = "missingText";
const char* P_PRODUCER = "producer";
const char* P_ORIGIN_TIME = "originTime";
const char* P_CRS = "crs";
const char* P_ICAO_CODE = "icaoCode";

std::string double2string(double d, unsigned int precision)
{
  try
  {
    std::stringstream ss;

    ss << std::fixed << std::setprecision(precision) << d;

    return ss.str();
  }
  catch (...)
  {
    throw Fmi::Exception::Trace(BCP, "Operation failed!");
  }
}

#if 0
std::string bbox2string(const SmartMet::Spine::BoundingBox& bbox, OGRSpatialReference& targetSRS)
{
  try
  {
    std::stringstream ss;

    unsigned int precision(targetSRS.IsGeographic() ? 6 : 1);

    if (targetSRS.EPSGTreatsAsLatLong())
    {
      ss << std::fixed << std::setprecision(precision) << bbox.yMin << "," << bbox.xMin << " "
         << bbox.yMax << "," << bbox.xMin << " " << bbox.yMax << "," << bbox.xMax << " "
         << bbox.yMin << "," << bbox.xMax << " " << bbox.yMin << "," << bbox.xMin;
    }
    else
    {
      ss << std::fixed << std::setprecision(precision) << bbox.xMin << "," << bbox.yMin << " "
         << bbox.xMax << "," << bbox.yMin << " " << bbox.xMax << "," << bbox.yMax << " "
         << bbox.xMin << "," << bbox.yMax << " " << bbox.xMin << "," << bbox.yMin;
    }

    return ss.str();
  }
  catch (...)
  {
    throw Fmi::Exception::Trace(BCP, "Operation failed!");
  }
}
#endif

FmiParameterName get_parameter(
    const std::shared_ptr<SmartMet::Plugin::WFS::StoredQueryConfig>& config,
    const std::string& param_name)
{
  try
  {
    auto cpid = config->get_mandatory_config_param<uint64_t>(param_name);
    return static_cast<FmiParameterName>(cpid);
  }
  catch (...)
  {
    throw Fmi::Exception::Trace(BCP, "Operation failed!");
  }
}

SmartMet::Engine::Querydata::ParameterOptions get_qengine_parameter(
    const SmartMet::Plugin::WFS::ProbabilityQueryParam& queryParam,
    const SmartMet::Spine::Parameter& smartmetParam)
{
  try
  {
    std::unique_ptr<Fmi::TimeFormatter> timeFormatter(Fmi::TimeFormatter::create("iso"));

    NFmiPoint nearestpoint(kFloatMissing, kFloatMissing);
    bool nearestFlag(false);
    std::string emptystring;

    SmartMet::Engine::Querydata::ParameterOptions qengine_param(smartmetParam,
                                                                queryParam.producer,
                                                                *(queryParam.loc),
                                                                queryParam.loc->country,
                                                                queryParam.loc->name,
                                                                *timeFormatter,
                                                                emptystring,
                                                                queryParam.language,
                                                                queryParam.outputLocale,
                                                                queryParam.tz_name,
                                                                nearestFlag,
                                                                0.0,
                                                                nearestpoint);

    return qengine_param;
  }
  catch (...)
  {
    throw Fmi::Exception::Trace(BCP, "Operation failed!");
  }
}

void populate_result_vector(
    const TS::TimeSeriesPtr& qengine_result_light,
    const TS::TimeSeriesPtr& qengine_result_moderate,
    const TS::TimeSeriesPtr& qengine_result_heavy,
    SmartMet::Plugin::WFS::WinterWeatherIntensityProbabilities& result_vector)
{
  try
  {
    unsigned int result_set_size(qengine_result_light->size());

    for (unsigned int i = 0; i < result_set_size; i++)
    {
      const TS::TimedValue& tv_light = qengine_result_light->at(i);
      const TS::TimedValue& tv_moderate = qengine_result_moderate->at(i);
      const TS::TimedValue& tv_heavy = qengine_result_heavy->at(i);

      if (!(std::get_if<double>(&tv_light.value)))
      {
        // nan-value is string
        break;
      }

      double light_prob = std::get<double>(tv_light.value);
      double moderate_prob = std::get<double>(tv_moderate.value);
      double heavy_prob = std::get<double>(tv_heavy.value);
      result_vector.emplace_back(tv_light.time.utc_time(), light_prob, moderate_prob, heavy_prob);
    }
  }
  catch (...)
  {
    throw Fmi::Exception::Trace(BCP, "Operation failed!");
  }
}

}  // anonymous namespace

namespace SmartMet
{
namespace Plugin
{
namespace WFS
{
StoredWWProbabilityQueryHandler::StoredWWProbabilityQueryHandler(
    SmartMet::Spine::Reactor* reactor,
    const StoredQueryConfig::Ptr& config,
    PluginImpl& pluginData,
    std::optional<std::string> templateFileName)

    : StoredQueryParamRegistry(config),
      SupportsExtraHandlerParams(config, false),
      RequiresGeoEngine(reactor),
      RequiresQEngine(reactor),
      StoredQueryHandlerBase(reactor, config, pluginData, templateFileName),
      SupportsLocationParameters(reactor, config, SUPPORT_KEYWORDS | INCLUDE_GEOIDS),
      SupportsBoundingBox(config, pluginData.get_crs_registry(), false),
      SupportsTimeParameters(config),
      SupportsTimeZone(reactor, config)
{
  try
  {
    register_scalar_param<int64_t>(
        P_FIND_NEAREST_VALID,
        "A non zero value of this parameters causes look-up of the nearest point from the model."
        );

    register_scalar_param<std::string>(
        P_LOCALE,
        "value of the locale (for example fi_FI.utf8)."
        );

    register_scalar_param<std::string>(
        P_MISSING_TEXT,
        "value that is returned when the value of the requested numeric field is missing."
        );

    register_scalar_param<std::string>(
        P_PRODUCER,
        "An array of the data producer names."
        );

    register_scalar_param<Fmi::DateTime>(
        P_ORIGIN_TIME,
        "The origin time of the weather models that should be used. This might be omitted in the query.",
        false
        );

    register_scalar_param<std::string>(
        P_CRS,
        "The coordinate projection used in the response."
        );

    register_array_param<std::string>(
        P_ICAO_CODE,
        "An array of ICAO identifiers. The ICAO identifier is a four-character alphanumeric code"
        " designating each airport around the world."
        );

    itsProbabilityConfigParams.probabilityUnit =
        config->get_mandatory_config_param<std::string>("probability_params.probabilityUnit");
    itsProbabilityConfigParams.intensityLight = config->get_mandatory_config_param<std::string>(
        "probability_params.precipitationIntensityLight");
    itsProbabilityConfigParams.intensityModerate = config->get_mandatory_config_param<std::string>(
        "probability_params.precipitationIntensityModerate");
    itsProbabilityConfigParams.intensityHeavy = config->get_mandatory_config_param<std::string>(
        "probability_params.precipitationIntensityHeavy");

    std::vector<std::string> configParamIds =
        config->get_mandatory_config_array<std::string>("probability_params.param_id", 0);

    for (const std::string& paramId : configParamIds)
    {
      ProbabilityConfigParam p;

      p.idLight = get_parameter(config, "probability_params." + paramId + ".idLight");
      p.idModerate = get_parameter(config, "probability_params." + paramId + ".idModerate");
      p.idHeavy = get_parameter(config, "probability_params." + paramId + ".idHeavy");
      p.precipitationType = config->get_mandatory_config_param<std::string>(
          "probability_params." + paramId + ".precipitationType");

      itsProbabilityConfigParams.params.push_back(p);
    }
  }
  catch (...)
  {
    throw Fmi::Exception::Trace(BCP, "Operation failed!");
  }
}

StoredWWProbabilityQueryHandler::~StoredWWProbabilityQueryHandler() = default;

std::string StoredWWProbabilityQueryHandler::get_handler_description() const
{
    return "Forecast data: for different winter weather conditions";
}

void StoredWWProbabilityQueryHandler::parseQueryResults(
    const ProbabilityQueryResultSet& query_results,
    const SmartMet::Spine::BoundingBox& bbox,
    const AirportLocationList& airp_llist,
    const std::string& language,
    const SmartMet::Spine::CRSRegistry& /*crsRegistry*/,
    const std::string& requestedCRS,
    const Fmi::DateTime& origintime,
    const Fmi::DateTime& modificationtime,
    const std::string& tz_name,
    CTPP::CDT& hash) const
{
  try
  {
    // create target spatial reference to get precision and coordinate order
    OGRSpatialReference targetSRS;
    targetSRS.SetAxisMappingStrategy(OAMS_TRADITIONAL_GIS_ORDER);
    std::string targetURN("urn:ogc:def:crs:" + requestedCRS);
    targetSRS.importFromURN(targetURN.c_str());

    // if geographic projection, precision is 6 digits, otherwise 1 digit
    unsigned int precision = ((targetSRS.IsGeographic()) ? 6 : 1);
    // coordinate order
    bool latLonOrder(targetSRS.EPSGTreatsAsLatLong());

    const SmartMet::Spine::BoundingBox& query_bbox = bbox;

    // handle lowerCorner and upperCorner
    if (latLonOrder)
    {
      hash["bbox_lower_corner"] = (double2string(query_bbox.yMin, precision) + " " +
                                   double2string(query_bbox.xMin, precision));
      hash["bbox_upper_corner"] = (double2string(query_bbox.yMax, precision) + " " +
                                   double2string(query_bbox.xMax, precision));
      hash["axis_labels"] = "Lat Long";
    }
    else
    {
      hash["bbox_lower_corner"] = (double2string(query_bbox.xMin, precision) + " " +
                                   double2string(query_bbox.yMin, precision));
      hash["bbox_upper_corner"] = (double2string(query_bbox.xMax, precision) + " " +
                                   double2string(query_bbox.yMax, precision));
      hash["axis_labels"] = "Long Lat";
    }

    std::string proj_uri = "UNKNOWN";
    plugin_impl.get_crs_registry().get_attribute(requestedCRS, "projUri", &proj_uri);

    Fmi::TimeZonePtr tzp = get_time_zone(tz_name);
    std::string runtime_timestamp = format_local_time(plugin_impl.get_time_stamp(), tzp);

    hash["proj_uri"] = proj_uri;
    hash["fmi_apikey"] = QueryBase::FMI_APIKEY_SUBST;
    hash["fmi_apikey_prefix"] = QueryBase::FMI_APIKEY_PREFIX_SUBST;
    hash["hostname"] = QueryBase::HOSTNAME_SUBST;
    hash["protocol"] = QueryBase::PROTOCOL_SUBST;
    hash["language"] = language;
    hash["response_timestamp"] = runtime_timestamp;

    // wfs members
    hash["wfs_members"] = CTPP::CDT(CTPP::CDT::ARRAY_VAL);

    unsigned int wfs_member_index(0);
    // iterate locations

    for (const AirportLocation& airp_loc : airp_llist)
    {
      SmartMet::Spine::LocationPtr loc = airp_loc.loc;

      WinterWeatherTypeProbabilities ww_tprobs = query_results.at(loc);

      std::vector<std::string> wwtypes;
      // Retrieve all wwtypes
      boost::copy(ww_tprobs | boost::adaptors::map_keys, std::back_inserter(wwtypes));

      for (const std::string& wwtype : wwtypes)
      {
        // own wfs_member for each precipitation type
        CTPP::CDT& wfs_member = hash["wfs_members"][wfs_member_index];
        wfs_member_index++;

        wfs_member["precipitation_form_id"] = wwtype;
        wfs_member["phenomenon_time"] = runtime_timestamp;
        wfs_member["analysis_time"] = format_local_time(origintime, tzp);
        wfs_member["resultTime"] = format_local_time(modificationtime, tzp);
        wfs_member["designator"] = loc->iso2;
        wfs_member["name"] = loc->name;
        wfs_member["location_indicator_icao"] = airp_loc.icao_code;
        wfs_member["field_elevation"] = double2string(loc->elevation, 1);

        auto transformation = crs_registry.create_transformation("EPSG::4326", requestedCRS);

        NFmiPoint p1(loc->longitude, loc->latitude);
        NFmiPoint p2 = transformation->transform(p1);

        double longitude(p2.X());
        double latitude(p2.Y());

        std::stringstream ss_pos;
        if (latLonOrder)
          ss_pos << double2string(latitude, precision) << " "
                 << double2string(longitude, precision);
        else
          ss_pos << double2string(longitude, precision) << " "
                 << double2string(latitude, precision);

        wfs_member["position"] = ss_pos.str();

        CTPP::CDT& result = wfs_member["result"];
        result["timesteps"] = CTPP::CDT(CTPP::CDT::ARRAY_VAL);

        WinterWeatherIntensityProbabilities ww_iprobs = ww_tprobs[wwtype];

        unsigned int timestep_index_index(0);

        for (const WinterWeatherProbability& ww_iprob : ww_iprobs)
        {
          std::string timestamp(format_local_time(ww_iprob.timestamp, tzp));

          CTPP::CDT& timestep_data = result["timesteps"][timestep_index_index];
          timestep_index_index++;

          timestep_data["precipitation_form_id"] = wwtype;
          timestep_data["date_time"] = timestamp;
          timestep_data["icao_code"] = airp_loc.icao_code;
          timestep_data["latitude"] = double2string(latitude, precision);
          timestep_data["longitude"] = double2string(longitude, precision);
          timestep_data["type_light"] = itsProbabilityConfigParams.intensityLight;
          timestep_data["type_moderate"] = itsProbabilityConfigParams.intensityModerate;
          timestep_data["type_heavy"] = itsProbabilityConfigParams.intensityHeavy;
          timestep_data["value_light"] = double2string(ww_iprob.light_probability, 1);
          timestep_data["value_moderate"] = double2string(ww_iprob.moderate_probability, 1);
          timestep_data["value_heavy"] = double2string(ww_iprob.heavy_probability, 1);
          timestep_data["unit"] = itsProbabilityConfigParams.probabilityUnit;
        }
      }
    }

    hash["number_matched"] = std::to_string(wfs_member_index);
    hash["number_returned"] = std::to_string(wfs_member_index);
  }
  catch (...)
  {
    throw Fmi::Exception::Trace(BCP, "Operation failed!");
  }
}

WinterWeatherIntensityProbabilities StoredWWProbabilityQueryHandler::getProbabilities(
    const ProbabilityQueryParam& queryParam) const
{
  try
  {
    WinterWeatherIntensityProbabilities ret;
    SmartMet::Engine::Querydata::ParameterOptions qengine_param_light =
	  get_qengine_parameter(queryParam, queryParam.paramLight);
    SmartMet::Engine::Querydata::ParameterOptions qengine_param_moderate =
        get_qengine_parameter(queryParam, queryParam.paramModerate);
    SmartMet::Engine::Querydata::ParameterOptions qengine_param_heavy =
        get_qengine_parameter(queryParam, queryParam.paramHeavy);

    TS::TimeSeriesPtr qengine_result_light =
        queryParam.q->values(qengine_param_light, queryParam.tlist);
    TS::TimeSeriesPtr qengine_result_moderate =
        queryParam.q->values(qengine_param_moderate, queryParam.tlist);
    TS::TimeSeriesPtr qengine_result_heavy =
        queryParam.q->values(qengine_param_heavy, queryParam.tlist);

    unsigned int result_set_size(qengine_result_light->size());
    // all intensities should have same timesteps
    if (qengine_result_moderate->size() != result_set_size ||
        qengine_result_heavy->size() != result_set_size)
    {
      std::ostringstream msg;
      msg << "Inconsistent timesteps in LIGHT, MODERATE, HEAVY Winter Weather Condition "
             "parameters: '"
          << queryParam.paramLight.name() << "', '" << queryParam.paramModerate.name() << "', '"
          << queryParam.paramHeavy.name() << "'";
      Fmi::Exception exception(BCP, msg.str());
      exception.addParameter(WFS_EXCEPTION_CODE, WFS_OPERATION_PROCESSING_FAILED);
      throw exception;
    }

    populate_result_vector(
        qengine_result_light, qengine_result_moderate, qengine_result_heavy, ret);

    return ret;
  }
  catch (...)
  {
    throw Fmi::Exception::Trace(BCP, "Operation failed!");
  }
}

void StoredWWProbabilityQueryHandler::query(const StoredQuery& query,
                                            const std::string& language,
					    const std::optional<std::string>&  /*hostname*/,
                                            std::ostream& output) const
{
  try
  {
    // 1) query precipitation probabilities from Querydata
    // 2) generate output xml

    const auto& sq_params = query.get_param_map();

    auto requestedCRS = sq_params.get_single<std::string>(P_CRS);

    std::string targetURN("urn:ogc:def:crs:" + requestedCRS);
    OGRSpatialReference sr;
    sr.SetAxisMappingStrategy(OAMS_TRADITIONAL_GIS_ORDER);
    if (sr.importFromURN(targetURN.c_str()) != OGRERR_NONE)
    {
      Fmi::Exception exception(BCP, "Invalid crs '" + requestedCRS + "'!");
      exception.addParameter("GDAL error", CPLGetLastErrorMsg());
      exception.addParameter(WFS_EXCEPTION_CODE, WFS_OPERATION_PROCESSING_FAILED);
      throw exception;
    }

    auto localeName(sq_params.get_single<std::string>(P_LOCALE));
    std::locale outputLocale(localeName.c_str());
    std::string tz_name(get_tz_name(sq_params));

    using LocationListItem = std::pair<std::string, SmartMet::Spine::LocationPtr>;
    std::list<LocationListItem> llist;

    get_location_options(sq_params, language, &llist);

    if (llist.empty())
    {
      std::cout << "No locations!!!!!!!!!!!!" << std::endl;
      return;
    }

    // bounding box where all locations must reside
    SmartMet::Spine::BoundingBox bbox;
    get_bounding_box(sq_params, requestedCRS, &bbox);

    // if requested CRS and bounding box CRS are different, do transformation
    if (requestedCRS.compare(bbox.crs) != 0)
      bbox = transform_bounding_box(bbox, requestedCRS);

    std::unique_ptr<OGRGeometry> geom;
    Fmi::OGR::CoordinatePoints geoCoordinates;
    geoCoordinates.emplace_back(bbox.xMin, bbox.yMin);
    geoCoordinates.emplace_back(bbox.xMin, bbox.yMax);
    geoCoordinates.emplace_back(bbox.xMax, bbox.yMax);
    geoCoordinates.emplace_back(bbox.xMax, bbox.yMin);
    geoCoordinates.emplace_back(bbox.xMin, bbox.yMin);
    geom.reset(Fmi::OGR::constructGeometry(geoCoordinates, wkbPolygon, 4326));

    // fetch all icao codes
    std::list<LocationListItem> llist_icao;
    get_location_options(sq_params, "icao", &llist_icao);

    // requested icao codes
    std::vector<std::string> icaoCodeVector;
    sq_params.get<std::string>(P_ICAO_CODE, std::back_inserter(icaoCodeVector));
    std::set<std::string> icaoCodeSet(icaoCodeVector.begin(), icaoCodeVector.end());

    AirportLocationList airp_llist;
    for (const LocationListItem& item : llist)
    {
      // if location not inside bounding box, ignore it
      OGRPoint point(item.second->longitude, item.second->latitude);
      if (!point.Within(geom.get()))
        continue;

      for (const LocationListItem& icao_item : llist_icao)
      {
        if (item.second->geoid == icao_item.second->geoid)
        {
          // if icao code not amongst requested, ignore location
          if (!icaoCodeSet.empty() &&
              icaoCodeSet.find(icao_item.second->name) == icaoCodeSet.end())
            break;

          airp_llist.emplace_back(icao_item.first, item.second);
          break;
        }
      }
    }

    auto producer = sq_params.get_single<std::string>(P_PRODUCER);
    auto missingText = sq_params.get_single<std::string>(P_MISSING_TEXT);
    std::optional<Fmi::DateTime> requested_origintime =
        sq_params.get_optional<Fmi::DateTime>(P_ORIGIN_TIME);

    SmartMet::Engine::Querydata::Q q;
    if (requested_origintime)
      q = q_engine->get(producer, *requested_origintime);
    else
      q = q_engine->get(producer);

    Fmi::DateTime origintime = q->originTime();
    Fmi::DateTime modificationtime = q->modificationTime();

    std::shared_ptr<TS::TimeSeriesGeneratorOptions> pTimeOptions =
        get_time_generator_options(sq_params);
    // get data in UTC
    const std::string zone = "UTC";
    auto tz = geo_engine->getTimeZones().time_zone_from_string(zone);
    TS::TimeSeriesGenerator::LocalTimeList tlist = TS::TimeSeriesGenerator::generate(
        *pTimeOptions, tz, get_plugin_impl().get_config().getMaxTimes());

    ProbabilityQueryResultSet query_results;
    // iterate locations
    for (const AirportLocation& airp_loc : airp_llist)
    {
      WinterWeatherTypeProbabilities wwprobs;

      // iterate winter weather condition parameters
      for (const ProbabilityConfigParam& configParam : itsProbabilityConfigParams.params)
      {
        // parameter read from configuration file
        SmartMet::Spine::Parameter paramLight(
            "", SmartMet::Spine::Parameter::Type::Data, configParam.idLight);
        SmartMet::Spine::Parameter paramModerate(
            "", SmartMet::Spine::Parameter::Type::Data, configParam.idModerate);
        SmartMet::Spine::Parameter paramHeavy(
            "", SmartMet::Spine::Parameter::Type::Data, configParam.idHeavy);

        ProbabilityQueryParam query_param(paramLight, paramModerate, paramHeavy, q, sr);
        query_param.tlist = tlist;
        query_param.loc = airp_loc.loc;  // item.second;
        query_param.producer = producer;
        query_param.bbox = bbox;
        query_param.missingText = missingText;
        query_param.language = language;
        query_param.outputLocale = outputLocale;
        query_param.tz_name = tz_name;
        query_param.precipitationType = configParam.precipitationType;

        // fetch probabilities for one precipitation type for all intensities
        wwprobs.insert(make_pair(configParam.precipitationType, getProbabilities(query_param)));
      }
      // probabilities for one location for all precipitation types
      query_results.insert(make_pair(airp_loc.loc, wwprobs));
    }

    SmartMet::Spine::CRSRegistry& crsRegistry = plugin_impl.get_crs_registry();
    CTPP::CDT hash;

    parseQueryResults(query_results,
                      bbox,
                      airp_llist,
                      language,
                      crsRegistry,
                      requestedCRS,
                      origintime,
                      modificationtime,
                      tz_name,
                      hash);

    // Format output
    format_output(hash, output, query.get_use_debug_format());
  }
  catch (...)
  {
    throw Fmi::Exception::Trace(BCP, "Operation failed!");
  }
}

}  // namespace WFS
}  // namespace Plugin
}  // namespace SmartMet

namespace
{
using namespace SmartMet::Plugin::WFS;

std::shared_ptr<SmartMet::Plugin::WFS::StoredQueryHandlerBase>
wfs_winterweather_probabilities_query_handler_create(SmartMet::Spine::Reactor* reactor,
                                                     const StoredQueryConfig::Ptr& config,
                                                     PluginImpl& pluginData,
                                                     const std::optional<std::string>& templateFileName)
{
  try
  {
    auto* qh = new StoredWWProbabilityQueryHandler(
        reactor, config, pluginData, templateFileName);
    std::shared_ptr<SmartMet::Plugin::WFS::StoredQueryHandlerBase> result(qh);
    return result;
  }
  catch (...)
  {
    throw Fmi::Exception::Trace(BCP, "Operation failed!");
  }
}
}  // namespace

SmartMet::Plugin::WFS::StoredQueryHandlerFactoryDef
    wfs_winterweather_probabilities_query_handler_factory(
        &wfs_winterweather_probabilities_query_handler_create);
