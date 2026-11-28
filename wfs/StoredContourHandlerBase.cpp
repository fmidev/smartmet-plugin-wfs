#include "StoredContourHandlerBase.h"
#include "Config.h"
#include "PluginImpl.h"
#include "QueryBase.h"
#include "RequestParameterMap.h"
#include "StoredQuery.h"
#include "StoredQueryConfig.h"
#include "StoredQueryParamRegistry.h"
#include "SupportsExtraHandlerParams.h"
#include "WfsException.h"
#include <ctpp2/CDT.hpp>
#include <engines/contour/Engine.h>
#include <engines/geonames/Engine.h>
#include <engines/gis/Engine.h>
#include <engines/grid/Engine.h>
#include <engines/grid/ParameterDetails.h>
#include <engines/querydata/Engine.h>
#include <gis/Box.h>
#include <grid-content/queryServer/definition/ParameterValues.h>
#include <grid-content/queryServer/definition/Query.h>
#include <grid-content/queryServer/definition/QueryConfigurator.h>
#include <grid-content/queryServer/definition/QueryParameter.h>
#include <grid-content/queryServer/definition/ServiceResults.h>
#include <grid-files/common/Attribute.h>
#include <grid-files/common/AttributeList.h>
#include <grid-files/common/GeneralFunctions.h>
#include <grid-files/common/ImagePaint.h>
#include <grid-files/common/Typedefs.h>
#include <grid-files/grid/Typedefs.h>
#include <macgyver/Cancellation.h>
#include <macgyver/Exception.h>
#include <macgyver/Hash.h>
#include <macgyver/LocalDateTime.h>
#include <macgyver/StringConversion.h>
#include <macgyver/TimeParser.h>
#include <macgyver/TimeZones.h>
#include <newbase/NFmiEnumConverter.h>
#include <newbase/NFmiMetTime.h>
#include <spine/CRSRegistry.h>
#include <spine/Parameter.h>
#include <spine/Value.h>
#include <sys/types.h>
#include <timeseries/TimeSeries.h>
#include <timeseries/TimeSeriesGenerator.h>
#include <timeseries/TimeSeriesGeneratorOptions.h>
#include <timeseries/TimeSeriesInclude.h>
#include <timeseries/TimeSeriesTypes.h>
#include <cpl_error.h>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <iostream>
#include <iterator>
#include <list>
#include <ogr_geometry.h>
#include <strings.h>

namespace SmartMet::ContentServer
{
class ServiceInterface;
}  // namespace SmartMet::ContentServer
namespace SmartMet::Spine
{
class Reactor;
}  // namespace SmartMet::Spine

namespace bw = SmartMet::Plugin::WFS;

namespace
{
const char* P_GRID = "grid";
const char* P_LIMITS = "limits";
const char* P_PRODUCER = "producer";
const char* P_ORIGIN_TIME = "originTime";
const char* P_CRS = "crs";
const char* P_SMOOTHING = "smoothing";
const char* P_SMOOTHING_DEGREE = "smoothing_degree";
const char* P_SMOOTHING_SIZE = "smoothing_size";
const char* P_IMAGE_DIR = "imageDir";
const char* P_IMAGE_FILE = "imageFile";

// Set the isoline values or isoband limits of a grid query parameter
void set_contour_values(SmartMet::QueryServer::QueryParameter& param,
                        const SmartMet::Engine::Contour::Options& options)
{
  if (!options.isovalues.empty())
  {
    param.mType = SmartMet::QueryServer::QueryParameter::Type::Isoline;
    param.mLocationType = SmartMet::QueryServer::QueryParameter::LocationType::Geometry;

    for (const double& isovalue : options.isovalues)
      param.mContourLowValues.push_back(isovalue);
  }
  else
  {
    param.mType = SmartMet::QueryServer::QueryParameter::Type::Isoband;
    param.mLocationType = SmartMet::QueryServer::QueryParameter::LocationType::Geometry;

    for (const auto& limit : options.limits)
    {
      if (limit.lolimit && limit.hilimit)
      {
        param.mContourLowValues.push_back(*(limit.lolimit));
        param.mContourHighValues.push_back(*(limit.hilimit));
      }
    }
  }
}

// Throw the error of a failed grid query
[[noreturn]] void throw_query_server_error(int result)
{
  Fmi::Exception exception(BCP, "The query server returns an error message!");
  exception.addParameter("Result", std::to_string(result));
  exception.addParameter("Message", SmartMet::QueryServer::getResultString(result));

  switch (result)
  {
    case SmartMet::QueryServer::Result::NO_PRODUCERS_FOUND:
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

// Create the geometries of WKB contours
std::vector<OGRGeometryPtr> wkb_geometries(SmartMet::T::ByteData_vec& valueData)
{
  std::vector<OGRGeometryPtr> geoms;
  for (auto& wkb : valueData)
  {
    auto* cwkb = reinterpret_cast<unsigned char*>(wkb.data());

    OGRGeometry* geom = nullptr;
    /*OGRErr err =*/OGRGeometryFactory::createFromWkb(cwkb, nullptr, &geom, wkb.size());
    if (geom != nullptr)
    {
      auto geomPtr = OGRGeometryPtr(geom);
      geoms.push_back(geomPtr);
    }
  }
  return geoms;
}

// Paint the WKB contours into an image file (for debugging purposes)
void paint_contour_image(unsigned char type,
                         SmartMet::T::ByteData_vec& valueData,
                         const std::string& filename)
{
  int width = 3600;   // atoi(query.mAttributeList.getAttributeValue("grid.width"));
  int height = 1800;  // atoi(query.mAttributeList.getAttributeValue("grid.height"));

  if (width > 0 && height > 0)
  {
    double mp = 10;
    SmartMet::ImagePaint imagePaint(width, height, 0xFFFFFFFF, 0x000000, 0xFFFF00, false, true);

    // ### Painting contours into the image:

    if (type == SmartMet::QueryServer::QueryParameter::Type::Isoband)
    {
      if (!valueData.empty())
      {
        uint c = 250;
        uint step = 250 / valueData.size();

        for (auto & it : valueData)
        {
          uint col = (c << 16) + (c << 8) + c;
          imagePaint.setFillColor(col);
          imagePaint.paintWkb(mp, mp, 180, 90, it);
          c = c - step;
        }
      }
    }
    else
    {
      imagePaint.setDrawColor(0x000000);
      imagePaint.paintWkb(mp, mp, 180, 90, valueData);
    }

    // ### Saving the image and releasing the image data:

    imagePaint.saveJpgImage(filename.c_str());
  }
}


// Add the parameter attributes of a grid query
void add_grid_param_attributes(SmartMet::T::AttributeList& attributeList,
                               const SmartMet::Engine::Grid::ParameterDetails_vec& parameters,
                               const std::string& producer,
                               const std::string& name,
                               const std::string& key)
{
  std::string prod;
  std::string geomId;
  std::string level;
  std::string levelId;
  std::string forecastType;
  std::string forecastNumber;

  size_t len = parameters.size();
  if (len > 0 && strcasecmp(parameters[0].mProducerName.c_str(), key.c_str()) != 0)
  {
    for (size_t t = 0; t < len; t++)
    {
      if (parameters[t].mLevelId > "")
        levelId = parameters[t].mLevelId;

      if (parameters[t].mLevel > "")
        level = parameters[t].mLevel;

      if (parameters[t].mForecastType > "")
        forecastType = parameters[t].mForecastType;

      if (parameters[t].mForecastNumber > "")
        forecastNumber = parameters[t].mForecastNumber;

      if (parameters[t].mGeometryId > "")
      {
        prod = parameters[t].mProducerName;
        geomId = parameters[t].mGeometryId;
      }
    }
    std::string param = name + ":" + prod + ":" + geomId + ":" + levelId + ":" + level + ":" +
                        forecastType + ":" + forecastNumber;
    attributeList.addAttribute("param", param);
  }
  else
  {
    attributeList.addAttribute("producer", producer);
    attributeList.addAttribute("param", name);
  }
}

// Add the time attributes of a grid query
void add_time_attributes(SmartMet::T::AttributeList& attributeList,
                         const TS::TimeSeriesGeneratorOptions& tOptions)
{
  if (tOptions.startTimeData)
    attributeList.addAttribute("startTime", "data");
  else
    attributeList.addAttribute("startTime", Fmi::to_iso_string(tOptions.startTime));

  if (tOptions.endTimeData)
    attributeList.addAttribute("endTime", "data");
  else
    attributeList.addAttribute("endTime", Fmi::to_iso_string(tOptions.endTime));

  if (tOptions.timeSteps)
    attributeList.addAttribute("timesteps", std::to_string(*tOptions.timeSteps));

  if (tOptions.timeStep)
    attributeList.addAttribute("timestep", std::to_string(*tOptions.timeStep));
}

// Read the 'limits' parameter of a coverage query
void read_coverage_limits(const bw::RequestParameterMap& sq_params,
                          bw::CoverageQueryParameter& qParam)
{
  std::vector<double> limits;
  sq_params.get<double>(P_LIMITS, std::back_inserter(limits), 0, 998, 2);
  if (limits.size() & 1)
  {
    Fmi::Exception exception(BCP, "Invalid list of doubles in parameter 'limits'!");
    exception.addParameter(WFS_EXCEPTION_CODE, WFS_OPERATION_PARSING_FAILED);
    throw exception;
  }
  for (std::size_t i = 0; i < limits.size(); i += 2)
  {
    const double& lower = limits[i];
    const double& upper = limits[i + 1];
    qParam.limits.emplace_back(lower, upper);
  }
}

// Add the smoothing attributes of a grid query (if smoothing is requested)
void add_smoothing_attributes(SmartMet::T::AttributeList& attributeList,
                              const bw::RequestParameterMap& sq_params)
{
  auto smoothing = sq_params.get_optional<bool>(P_SMOOTHING, false);
  if (smoothing)
  {
    auto smoothing_degree = sq_params.get_optional<uint64_t>(P_SMOOTHING_DEGREE, 2);
    auto smoothing_size = sq_params.get_optional<uint64_t>(P_SMOOTHING_SIZE, 2);

    if (smoothing_degree)
      attributeList.addAttribute("contour.smoothingDegree", std::to_string(smoothing_degree));

    if (smoothing_size)
      attributeList.addAttribute("contour.smoothingSize", std::to_string(smoothing_size));
  }
}

// The analysis and modification times of the last grid query result having an analysis time
void get_analysis_times(SmartMet::QueryServer::Query& gridQuery,
                        std::string& analysisTimeStr,
                        std::string& modificationTimeStr)
{
  for (auto& param : gridQuery.mQueryParameterList)
  {
    for (auto& val : param.mValueList)
    {
      if (val->mAnalysisTime > " ")
      {
        analysisTimeStr = val->mAnalysisTime;
        modificationTimeStr = SmartMet::utcTimeFromTimeT(val->mModificationTime);
      }
    }
  }
}
}  // anonymous namespace

bw::StoredContourQueryHandler::StoredContourQueryHandler(
    SmartMet::Spine::Reactor* reactor,
    const bw::StoredQueryConfig::Ptr& config,
    PluginImpl& plugin_data,
    const std::optional<std::string>& template_file_name)

    : StoredQueryParamRegistry(config),
      SupportsExtraHandlerParams(config, false),
      RequiresGridEngine(reactor),
      RequiresContourEngine(reactor),
      RequiresQEngine(reactor),
      RequiresGeoEngine(reactor),
      bw::StoredQueryHandlerBase(reactor, config, plugin_data, template_file_name),
      bw::SupportsBoundingBox(config, plugin_data.get_crs_registry(), false),
      bw::SupportsTimeParameters(config),
      bw::SupportsTimeZone(reactor, config)
{
  try
  {
    register_scalar_param<std::string>(
        P_PRODUCER,
        "An array of the data producer names"
        );

    register_scalar_param<Fmi::DateTime>(
        P_ORIGIN_TIME,
        "The origin time of the weather models that should be used. This might be omitted in the query",
        false);

    register_scalar_param<std::string>(
        P_CRS,
        "The coordinate projection used in the response"
        );

    if (config->find_setting(config->get_root(), "handler_params.imageDir", false))
      register_scalar_param<std::string>(
          P_IMAGE_DIR,
          ""
          );

    if (config->find_setting(config->get_root(), "handler_params.imageFile", false))
      register_scalar_param<std::string>(
          P_IMAGE_FILE,
          ""
          );

    if (config->find_setting(config->get_root(), "handler_params.limits", false))
      register_array_param<double>(
          P_LIMITS,
          "An array of comma separated value ranges which are used in the contours. The value ranges"
          " are expressed as comma separated value pairs. For example, two ranges: from 1.05 to 3"
          " and from 4 to 7.85 would be expressed with an array [1.05,3,4,7.85].",
          0,
          999,
          2);

    if (config->find_setting(config->get_root(), "handler_params.smoothing", false))
        register_scalar_param<bool>(
            P_SMOOTHING,
            ""
            );

    if (config->find_setting(config->get_root(), "handler_params.smoothing_degree", false))
      register_scalar_param<uint64_t>(
          P_SMOOTHING_DEGREE,
          ""
          );

    if (config->find_setting(config->get_root(), "handler_params.smoothing_size", false))
      register_scalar_param<uint64_t>(
          P_SMOOTHING_SIZE,
          ""
          );

    // read contour parameters from config and check validity
    name = config->get_mandatory_config_param<std::string>("contour_param.name");
    auto cpid = config->get_mandatory_config_param<uint64_t>("contour_param.id");

    // check parameter id
    NFmiEnumConverter ec;
    std::string pname = ec.ToString(cpid);
    if (pname.empty())
    {
      Fmi::Exception exception(BCP, "Invalid contour parameter id '" + std::to_string(cpid) + "'!");
      exception.addParameter(WFS_EXCEPTION_CODE, WFS_INVALID_PARAMETER_VALUE);
      throw exception;
    }
    id = static_cast<FmiParameterName>(cpid);
  }
  catch (...)
  {
    throw Fmi::Exception::Trace(BCP, "Operation failed!");
  }
}

bw::StoredContourQueryHandler::~StoredContourQueryHandler() = default;

bw::ContourQueryResultSet bw::StoredContourQueryHandler::getContours(
    const ContourQueryParameter& queryParameter) const
{
  try
  {
    const std::string& data_source = get_data_source();
    bool gridengine_disabled = is_gridengine_disabled();

    if (!gridengine_disabled && data_source == P_GRID &&
        !queryParameter.gridQuery.mQueryParameterList.empty())
    {
      return getContours_gridEngine(queryParameter);
    }

    return getContours_qEngine(queryParameter);
  }
  catch (...)
  {
    throw Fmi::Exception::Trace(BCP, "Operation failed!");
  }
}

bw::ContourQueryResultSet bw::StoredContourQueryHandler::getContours_qEngine(
    const ContourQueryParameter& queryParameter) const
{
  try
  {
    ContourQueryResultSet ret;

    for (const auto& timestep : queryParameter.tlist)
    {
      Fmi::check_cancelled();

      Fmi::DateTime utctime(timestep.utc_time());

      SmartMet::Engine::Contour::Options options(getContourEngineOptions(utctime, queryParameter));

      if (queryParameter.smoothing)
      {
        options.filter_degree = queryParameter.smoothing_degree;
        options.filter_size = queryParameter.smoothing_size;
      }

      // A time step outside the data has no contours, other errors are reported
      const auto validtimes = queryParameter.q->validTimes();
      if (!validtimes || validtimes->empty() || utctime < validtimes->front() ||
          utctime > validtimes->back())
        continue;

      std::vector<OGRGeometryPtr> geoms;

      {
        auto qhash = queryParameter.q->hashValue();
        auto valueshash = qhash;
        Fmi::hash_combine(valueshash, options.data_hash_value());

        // Select the data

        if (!queryParameter.q->param(options.parameter.number()))
        {
          throw Fmi::Exception(BCP, "Parameter '" + options.parameter.name() + "' unavailable.")
              .addParameter(WFS_EXCEPTION_CODE, WFS_INVALID_PARAMETER_VALUE);
        }

        if (!queryParameter.q->firstLevel())
        {
          throw Fmi::Exception(BCP, "Unable to set first level in querydata.");
        }

        // Select the level.
        if (options.level)
        {
          if (!queryParameter.q->selectLevel(*options.level))
          {
            throw Fmi::Exception(
                BCP, "Level value " + Fmi::to_string(*options.level) + " is not available.")
                .addParameter(WFS_EXCEPTION_CODE, WFS_INVALID_PARAMETER_VALUE);
          }
        }

        auto matrix = q_engine->getValues(queryParameter.q, valueshash, options.time);
        CoordinatesPtr coords = q_engine->getWorldCoordinates(queryParameter.q, queryParameter.sr);

        geoms = contour_engine->contour(qhash, queryParameter.sr, *matrix, *coords, options);
      }
#ifdef MYDEBUG
      if (pGeom->getGeometryType() == wkbMultiPolygon)
      {
        std::cout << "MULTIPOLYGON" << std::endl;
      }
      else if (pGeom->getGeometryType() == wkbPolygon)
      {
        std::cout << "POLYGON" << std::endl;
      }
      else if (pGeom->getGeometryType() == wkbLinearRing)
      {
        std::cout << "LINEAR RING" << std::endl;
      }
      else if (pGeom->getGeometryType() == wkbLineString)
      {
        std::cout << "LINE STRING" << std::endl;
      }
      else if (pGeom->getGeometryType() == wkbMultiLineString)
      {
        std::cout << "MULTILINE STRING" << std::endl;
      }
      else if (pGeom->getGeometryType() == wkbGeometryCollection)
      {
        std::cout << "GEOMETRY COLLECTION" << std::endl;
      }
      else
      {
        std::cout << "Unknown geometry: " << pGeom->getGeometryType() << std::endl;
      }
#endif

      // if no geometry just continue
      if (geoms.empty())
        continue;

      // clip the geometry into bounding box
      Fmi::Box bbox(queryParameter.bbox.xMin,
                    queryParameter.bbox.yMin,
                    queryParameter.bbox.xMax,
                    queryParameter.bbox.yMax,
                    0,
                    0);

      ContourQueryResultPtr cgr(new ContourQueryResult());
      for (auto geom : geoms)
      {
        clipGeometry(geom, bbox);
        cgr->area_geoms.emplace_back(utctime, geom);
      }
      ret.push_back(cgr);
    }
    return ret;
  }
  catch (...)
  {
    throw Fmi::Exception::Trace(BCP, "Operation failed!");
  }
}

void bw::StoredContourQueryHandler::add_clipped_contours(
    ContourQueryResultSet& ret,
    const std::vector<OGRGeometryPtr>& geoms,
    const Fmi::DateTime& utcTime,
    const ContourQueryParameter& queryParameter) const
{
  // clip the geometry into bounding box
  Fmi::Box bbox(queryParameter.bbox.xMin,
                queryParameter.bbox.yMin,
                queryParameter.bbox.xMax,
                queryParameter.bbox.yMax,
                0,
                0);

  ContourQueryResultPtr cgr(new ContourQueryResult());
  for (auto geom : geoms)
  {
    clipGeometry(geom, bbox);
    cgr->area_geoms.emplace_back(utcTime, geom);
  }
  ret.push_back(cgr);
}

bw::ContourQueryResultSet bw::StoredContourQueryHandler::getContours_gridEngine(
    const ContourQueryParameter& queryParameter) const
{
  try
  {
    if (!grid_engine || !grid_engine->isEnabled())
      throw Fmi::Exception(BCP, "The grid-engine is disabled!");

    std::shared_ptr<ContentServer::ServiceInterface> contentServer =
        grid_engine->getContentServer_sptr();
    TS::Value missing_value = TS::None();
    ContourQueryResultSet ret;

    const char* urnStr = queryParameter.gridQuery.mAttributeList.getAttributeValue("grid.urn");

    std::string targetURN("urn:ogc:def:crs:EPSG:4326");
    if (urnStr != nullptr)
      targetURN = urnStr;

    OGRSpatialReference sr;
    if (sr.importFromURN(targetURN.c_str()) != OGRERR_NONE)
    {
      Fmi::Exception exception(BCP, "Invalid crs '" + targetURN + "'!");
      exception.addParameter("GDAL error", CPLGetLastErrorMsg());
      exception.addParameter(WFS_EXCEPTION_CODE, WFS_OPERATION_PARSING_FAILED);
      throw exception;
    }

    // QueryServer::Query query(queryParameter.gridQuery);

    Fmi::DateTime utctime;
    SmartMet::Engine::Contour::Options options(getContourEngineOptions(utctime, queryParameter));

    for (auto& param : queryParameter.gridQuery.mQueryParameterList)
      set_contour_values(param, options);

    queryParameter.gridQuery.mAttributeList.setAttribute(
        "contour.coordinateType", std::to_string(T::CoordinateTypeValue::LATLON_COORDINATES));

    int result = grid_engine->executeQuery(queryParameter.gridQuery);
    if (result != 0)
      throw_query_server_error(result);

    T::Attribute* imageDir =
        queryParameter.gridQuery.mAttributeList.getAttribute("contour.imageDir");
    T::Attribute* imageFile =
        queryParameter.gridQuery.mAttributeList.getAttribute("contour.imageFile");

    for (auto param = queryParameter.gridQuery.mQueryParameterList.begin();
         param != queryParameter.gridQuery.mQueryParameterList.end();
         ++param)
    {
      for (auto val = param->mValueList.begin(); val != param->mValueList.end(); ++val)
      {
        Fmi::check_cancelled();

        std::vector<OGRGeometryPtr> geoms;
        Fmi::DateTime utcTime = Fmi::date_time::from_time_t((*val)->mForecastTimeUTC);
        // Fmi::DateTime utcTime = Fmi::TimeParser::parse_iso((*val)->mForecastTime);

        if (!(*val)->mValueData.empty())
        {
          geoms = wkb_geometries((*val)->mValueData);

          if (imageDir != nullptr && imageDir->mValue > " " && imageFile != nullptr &&
              imageFile->mValue > " ")
          {
            // Contours can be painted and saved as images. This functionality
            // is usually used for debugging purposes.

            paint_contour_image(param->mType,
                                (*val)->mValueData,
                                imageDir->mValue + "/" + imageFile->mValue);
          }
        }

        if (!geoms.empty())
          add_clipped_contours(ret, geoms, utcTime, queryParameter);
      }
    }

    return ret;
  }
  catch (...)
  {
    throw Fmi::Exception::Trace(BCP, "Operation failed!");
  }
}

void bw::StoredContourQueryHandler::parsePolygon(OGRPolygon* polygon,
                                                 bool latLonOrder,
                                                 unsigned int precision,
                                                 CTPP::CDT& polygon_patch) const
{
  try
  {
    OGRGeometry* pExteriorRing(polygon->getExteriorRing());

    pExteriorRing->assignSpatialReference(polygon->getSpatialReference());

    polygon_patch["exterior_ring"] = formatCoordinates(pExteriorRing, latLonOrder, precision);
    polygon_patch["interior_rings"] = CTPP::CDT(CTPP::CDT::ARRAY_VAL);

    int num_interior_rings = polygon->getNumInteriorRings();

    // iterate interior rings of polygon
    for (int k = 0; k < num_interior_rings; k++)
    {
      OGRGeometry* pInteriorRing(polygon->getInteriorRing(k));

      pInteriorRing->assignSpatialReference(polygon->getSpatialReference());
      polygon_patch["interior_rings"][k] = formatCoordinates(pInteriorRing, latLonOrder, precision);
    }
  }
  catch (...)
  {
    throw Fmi::Exception::Trace(BCP, "Operation failed!");
  }
}

void bw::StoredContourQueryHandler::query(const StoredQuery& stored_query,
                                          const std::string& language,
                                          const std::optional<std::string>&  /*hostname*/,
                                          std::ostream& output) const
{
  try
  {
    const auto& sq_params = stored_query.get_param_map();
    auto producerName = sq_params.get_single<std::string>(P_PRODUCER);
    std::string dataSource = get_plugin_impl().get_data_source();
    bool gridengine_disabled = get_plugin_impl().is_gridengine_disabled();

    if (!gridengine_disabled && dataSource == P_GRID && grid_engine->isEnabled() &&
        grid_engine->isGridProducer(producerName))
    {
      query_gridEngine(stored_query, language, output);
    }
    else
    {
      query_qEngine(stored_query, language, output);
    }
  }
  catch (...)
  {
    throw Fmi::Exception::Trace(BCP, "Operation failed!");
  }
}

std::string bw::StoredContourQueryHandler::get_cache_key_qualifier(
    const RequestParameterMap& params) const
{
  try
  {
    // An explicitly requested origin time is already part of the cache key.
    if (params.count(P_ORIGIN_TIME) > 0 || params.count(P_PRODUCER) == 0)
      return {};

    const auto producer = params.get_single<std::string>(P_PRODUCER);
    const std::string dataSource = get_plugin_impl().get_data_source();
    const bool gridengine_disabled = get_plugin_impl().is_gridengine_disabled();

    // Resolve the origin time from the same backend the query itself will use.
    if (!gridengine_disabled && dataSource == P_GRID && grid_engine->isEnabled() &&
        grid_engine->isGridProducer(producer))
    {
      return get_grid_generation_qualifier({producer});
    }

    return get_qengine_origintime_qualifier(producer);
  }
  catch (...)
  {
    throw Fmi::Exception::Trace(BCP, "Operation failed!");
  }
}

void bw::StoredContourQueryHandler::query_qEngine(const StoredQuery& stored_query,
                                                  const std::string& language,
                                                  std::ostream& output) const
{
  try
  {
    // 1) query geometries from contour engine; iterate timesteps
    // 2) if bounding box given, clip the polygons
    // 3) generate output xml

    const auto& sq_params = stored_query.get_param_map();

    auto requestedCRS = sq_params.get_optional<std::string>(P_CRS, "EPSG::4326");

    std::string targetURN("urn:ogc:def:crs:" + requestedCRS);
    OGRSpatialReference sr;
    sr.SetAxisMappingStrategy(OAMS_TRADITIONAL_GIS_ORDER);
    if (sr.importFromURN(targetURN.c_str()) != OGRERR_NONE)
    {
      Fmi::Exception exception(BCP, "Invalid crs '" + requestedCRS + "'!");
      exception.addParameter(WFS_EXCEPTION_CODE, WFS_OPERATION_PARSING_FAILED);
      throw exception;
    }

    auto producer = sq_params.get_single<std::string>(P_PRODUCER);
    std::optional<Fmi::DateTime> requested_origintime =
        sq_params.get_optional<Fmi::DateTime>(P_ORIGIN_TIME);

    SmartMet::Engine::Querydata::Q q;
    if (requested_origintime)
      q = q_engine->get(producer, *requested_origintime);
    else
      q = q_engine->get(producer);

    Fmi::DateTime origintime = q->originTime();
    Fmi::DateTime modificationtime = q->modificationTime();

    SmartMet::Spine::Parameter parameter(name, SmartMet::Spine::Parameter::Type::Data, id);

    std::shared_ptr<ContourQueryParameter> query_param = getQueryParameter(parameter, q, sr);
    auto* qParam = dynamic_cast<CoverageQueryParameter*>(query_param.get());
    if (qParam)
      read_coverage_limits(sq_params, *qParam);

    query_param->smoothing = sq_params.get_optional<bool>(P_SMOOTHING, false);
    query_param->smoothing_degree = sq_params.get_optional<uint64_t>(P_SMOOTHING_DEGREE, 2);
    query_param->smoothing_size = sq_params.get_optional<uint64_t>(P_SMOOTHING_SIZE, 2);

    std::shared_ptr<TS::TimeSeriesGeneratorOptions> pTimeOptions =
        get_time_generator_options(sq_params);

    // get data in UTC
    const std::string zone = "UTC";
    auto tz = geo_engine->getTimeZones().time_zone_from_string(zone);
    query_param->tlist = TS::TimeSeriesGenerator::generate(
        *pTimeOptions, tz, get_plugin_impl().get_config().getMaxTimes());
    query_param->tz_name = get_tz_name(sq_params);

    CTPP::CDT hash;

    get_bounding_box(sq_params, requestedCRS, &(query_param->bbox));

    // if requested CRS and bounding box CRS are different, do transformation
    if (requestedCRS.compare(query_param->bbox.crs) != 0)
      query_param->bbox = transform_bounding_box(query_param->bbox, requestedCRS);

    std::vector<ContourQueryResultPtr> query_results(processQuery(*query_param));

    SmartMet::Spine::CRSRegistry& crsRegistry = plugin_impl.get_crs_registry();

    parseQueryResults(query_results,
                      query_param->bbox,
                      language,
                      crsRegistry,
                      requestedCRS,
                      origintime,
                      modificationtime,
                      query_param->tz_name,
                      hash);

    // Format output
    format_output(hash, output, stored_query.get_use_debug_format());
  }
  catch (...)
  {
    throw Fmi::Exception::Trace(BCP, "Operation failed!");
  }
}

void bw::StoredContourQueryHandler::query_gridEngine(const StoredQuery& stored_query,
                                                     const std::string& language,
                                                     std::ostream& output) const
{
  try
  {
    if (!grid_engine || !grid_engine->isEnabled())
      throw Fmi::Exception(BCP, "The grid-engine is disabled!");

    QueryServer::QueryConfigurator queryConfigurator;
    T::AttributeList attributeList;

    const auto& sq_params = stored_query.get_param_map();

    auto requestedCRS = sq_params.get_optional<std::string>(P_CRS, "EPSG::4326");

    std::string targetURN("urn:ogc:def:crs:" + requestedCRS);
    OGRSpatialReference sr;
    if (sr.importFromURN(targetURN.c_str()) != OGRERR_NONE)
    {
      Fmi::Exception exception(BCP, "Invalid crs '" + requestedCRS + "'!");
      exception.addParameter(WFS_EXCEPTION_CODE, WFS_OPERATION_PARSING_FAILED);
      throw exception;
    }
    sr.SetAxisMappingStrategy(OAMS_TRADITIONAL_GIS_ORDER);

    auto producer = sq_params.get_single<std::string>(P_PRODUCER);

    std::optional<Fmi::DateTime> requested_origintime =
        sq_params.get_optional<Fmi::DateTime>(P_ORIGIN_TIME);
    if (requested_origintime)
    {
      std::string originTime = to_iso_string(*requested_origintime);
      attributeList.addAttribute("analysisTime", originTime);
    }

    Engine::Grid::ParameterDetails_vec parameters;

    std::string pName = name;
    std::string interpolationMethod;
    auto pos = pName.find(".raw");
    if (pos != std::string::npos)
    {
      attributeList.addAttribute("areaInterpolationMethod",
                                 std::to_string(T::AreaInterpolationMethod::Linear));
      pName.erase(pos, 4);
    }

    std::string key = producer + ";" + pName;

    grid_engine->getParameterDetails(producer, pName, parameters);

    add_grid_param_attributes(attributeList, parameters, producer, name, key);

    std::shared_ptr<TS::TimeSeriesGeneratorOptions> tOptions =
        get_time_generator_options(sq_params);

    add_time_attributes(attributeList, *tOptions);

    attributeList.addAttribute("timezone", "UTC");

    SmartMet::Engine::Querydata::Q q;
    SmartMet::Spine::Parameter parameter(name, SmartMet::Spine::Parameter::Type::Data, id);
    std::shared_ptr<ContourQueryParameter> query_param = getQueryParameter(parameter, q, sr);

    auto* qParam = dynamic_cast<CoverageQueryParameter*>(query_param.get());
    if (qParam)
      read_coverage_limits(sq_params, *qParam);

    query_param->smoothing = sq_params.get_optional<bool>(P_SMOOTHING, false);
    query_param->smoothing_degree = sq_params.get_optional<uint64_t>(P_SMOOTHING_DEGREE, 2);
    query_param->smoothing_size = sq_params.get_optional<uint64_t>(P_SMOOTHING_SIZE, 2);

    std::shared_ptr<TS::TimeSeriesGeneratorOptions> pTimeOptions =
        get_time_generator_options(sq_params);
    const std::string zone = "UTC";
    auto tz = geo_engine->getTimeZones().time_zone_from_string(zone);
    query_param->tlist = TS::TimeSeriesGenerator::generate(
        *pTimeOptions, tz, get_plugin_impl().get_config().getMaxTimes());
    query_param->tz_name = get_tz_name(sq_params);
    get_bounding_box(sq_params, requestedCRS, &(query_param->bbox));

    // if requested CRS and bounding box CRS are different, do transformation
    if (requestedCRS.compare(query_param->bbox.crs) != 0)
      query_param->bbox = transform_bounding_box(query_param->bbox, requestedCRS);

    // attributeList.print(std::cout,0,0);
    queryConfigurator.configure(query_param->gridQuery, attributeList);

    add_smoothing_attributes(query_param->gridQuery.mAttributeList, sq_params);

    /*
        T::Coordinate_vec coordinates;
        coordinates.push_back(T::Coordinate(query_param->bbox.xMin,query_param->bbox.yMin));
        coordinates.push_back(T::Coordinate(query_param->bbox.xMax,query_param->bbox.yMax));
        query_param->gridQuery.mAreaCoordinates.push_back(coordinates);
    */

    char tmp[100];
    query_param->gridQuery.mAttributeList.addAttribute("grid.urn", targetURN);
    (void)snprintf(tmp, sizeof(tmp),
            "%f,%f,%f,%f",
            query_param->bbox.xMin,
            query_param->bbox.yMin,
            query_param->bbox.xMax,
            query_param->bbox.yMax);
    query_param->gridQuery.mAttributeList.addAttribute("grid.bbox", tmp);
    query_param->gridQuery.mAttributeList.addAttribute("grid.width", "1000");
    query_param->gridQuery.mAttributeList.addAttribute("grid.height", "1000");

    auto imageFile = sq_params.get_optional<std::string>(P_IMAGE_FILE, "");
    if (imageFile > " ")
      query_param->gridQuery.mAttributeList.addAttribute("contour.imageFile", imageFile);

    auto imageDir = sq_params.get_optional<std::string>(P_IMAGE_DIR, "");
    if (imageDir > " ")
      query_param->gridQuery.mAttributeList.addAttribute("contour.imageDir", imageDir);

    // query_param->gridQuery.print(std::cout,0,0);

    std::vector<ContourQueryResultPtr> query_results(processQuery(*query_param));

    SmartMet::Engine::Gis::CRSRegistry& crsRegistry = plugin_impl.get_crs_registry();

    std::string analysisTimeStr;
    std::string modificationTimeStr;

    get_analysis_times(query_param->gridQuery, analysisTimeStr, modificationTimeStr);

    CTPP::CDT hash;
    Fmi::DateTime origintime;
    Fmi::DateTime modificationtime;

    if (analysisTimeStr > " ")
      origintime = Fmi::DateTime(Fmi::TimeParser::parse_iso(analysisTimeStr));

    if (modificationTimeStr > " ")
      modificationtime = Fmi::DateTime(Fmi::TimeParser::parse_iso(modificationTimeStr));

    parseQueryResults(query_results,
                      query_param->bbox,
                      language,
                      crsRegistry,
                      requestedCRS,
                      origintime,
                      modificationtime,
                      query_param->tz_name,
                      hash);

    // Format output
    format_output(hash, output, stored_query.get_use_debug_format());
  }
  catch (...)
  {
    throw Fmi::Exception::Trace(BCP, "Operation failed!");
  }
}

std::string bw::StoredContourQueryHandler::double2string(double d, unsigned int precision) const
{
  switch (precision)
  {
    case 0:
      return Fmi::to_string("%.0f", d);
    case 1:
      return Fmi::to_string("%.1f", d);
    case 2:
      return Fmi::to_string("%.2f", d);
    case 3:
      return Fmi::to_string("%.3f", d);
    case 4:
      return Fmi::to_string("%.4f", d);
    case 5:
      return Fmi::to_string("%.5f", d);
    case 6:
      return Fmi::to_string("%.6f", d);
    case 7:
      return Fmi::to_string("%.7f", d);
    case 8:
      return Fmi::to_string("%.8f", d);
    case 9:
      return Fmi::to_string("%.9f", d);
    case 10:
      return Fmi::to_string("%.10f", d);
    case 11:
      return Fmi::to_string("%.11f", d);
    case 12:
      return Fmi::to_string("%.12f", d);
    case 13:
      return Fmi::to_string("%.13f", d);
    case 14:
      return Fmi::to_string("%.14f", d);
    case 15:
      return Fmi::to_string("%.15f", d);
    default:
      return Fmi::to_string("%.16f", d);
  }
}

std::string bw::StoredContourQueryHandler::bbox2string(const SmartMet::Spine::BoundingBox& bbox,
                                                       const OGRSpatialReference& targetSRS) const
{
  unsigned int precision(targetSRS.IsGeographic() ? 6 : 1);

  if (targetSRS.EPSGTreatsAsLatLong())
  {
    return (double2string(bbox.yMin, precision) + ',' + double2string(bbox.xMin, precision) + ' ' +
            double2string(bbox.yMax, precision) + ',' + double2string(bbox.xMin, precision) + ' ' +
            double2string(bbox.yMax, precision) + ',' + double2string(bbox.xMax, precision) + ' ' +
            double2string(bbox.yMin, precision) + ',' + double2string(bbox.xMax, precision) + ' ' +
            double2string(bbox.yMin, precision) + ',' + double2string(bbox.xMin, precision));
  }

  return (double2string(bbox.xMin, precision) + ',' + double2string(bbox.yMin, precision) + ' ' +
          double2string(bbox.xMax, precision) + ',' + double2string(bbox.yMin, precision) + ' ' +
          double2string(bbox.xMax, precision) + ',' + double2string(bbox.yMax, precision) + ' ' +
          double2string(bbox.xMin, precision) + ',' + double2string(bbox.yMax, precision) + ' ' +
          double2string(bbox.xMin, precision) + ',' + double2string(bbox.yMin, precision));
}

std::string bw::StoredContourQueryHandler::formatCoordinates(const OGRGeometry* geom,
                                                             bool latLonOrder,
                                                             unsigned int precision) const
{
  std::string ret;
  const auto* lineString = reinterpret_cast<const OGRLineString*>(geom);

  int num_points = lineString->getNumPoints();
  OGRPoint point;
  for (int i = 0; i < num_points; i++)
  {
    lineString->getPoint(i, &point);
    if (!ret.empty())
      ret += ',';
    if (latLonOrder)
      ret += double2string(point.getY(), precision) + ' ' + double2string(point.getX(), precision);
    else
      ret += double2string(point.getX(), precision) + ' ' + double2string(point.getY(), precision);
  }

  return ret;
}

void bw::StoredContourQueryHandler::parseGeometry(OGRGeometry* geom,
                                                  bool latLonOrder,
                                                  unsigned int precision,
                                                  CTPP::CDT& result) const
{
  try
  {
    if (geom->getGeometryType() == wkbMultiPolygon)
    {
      result["surface_members"] = CTPP::CDT(CTPP::CDT::ARRAY_VAL);
      auto* pMultiPolygon = reinterpret_cast<OGRMultiPolygon*>(geom);
      int num_geometries = pMultiPolygon->getNumGeometries();

      // iterate polygons
      for (int i = 0; i < num_geometries; i++)
      {
        CTPP::CDT& polygon_patch = result["surface_members"][i];
        auto* pPolygon = pMultiPolygon->getGeometryRef(i);
        pPolygon->assignSpatialReference(pMultiPolygon->getSpatialReference());
        parsePolygon(pPolygon, latLonOrder, precision, polygon_patch);
      }
    }
    else if (geom->getGeometryType() == wkbPolygon)
    {
      result["surface_members"] = CTPP::CDT(CTPP::CDT::ARRAY_VAL);
      auto* pPolygon = reinterpret_cast<OGRPolygon*>(geom);
      CTPP::CDT& polygon_patch = result["surface_members"][0];
      parsePolygon(pPolygon, latLonOrder, precision, polygon_patch);
    }
    else if (geom->getGeometryType() == wkbLinearRing)
    {
      result["surface_members"] = CTPP::CDT(CTPP::CDT::ARRAY_VAL);
      auto* pLinearRing = reinterpret_cast<OGRLinearRing*>(geom);
      OGRPolygon polygon;
      polygon.addRing(pLinearRing);
      CTPP::CDT& polygon_patch = result["surface_members"][0];
      parsePolygon(&polygon, latLonOrder, precision, polygon_patch);
    }
    else if (geom->getGeometryType() == wkbLineString)
    {
      result["isolines"] = CTPP::CDT(CTPP::CDT::ARRAY_VAL);
      auto* pLineString = reinterpret_cast<OGRLineString*>(geom);
      CTPP::CDT& linestring_patch = result["isolines"][0];
      linestring_patch["coordinates"] = formatCoordinates(pLineString, latLonOrder, precision);
    }
    else if (geom->getGeometryType() == wkbMultiLineString)
    {
      result["isolines"] = CTPP::CDT(CTPP::CDT::ARRAY_VAL);
      auto* pMultiLineString = reinterpret_cast<OGRMultiLineString*>(geom);
      for (int i = 0; i < pMultiLineString->getNumGeometries(); i++)
      {
        CTPP::CDT& linestring_patch = result["isolines"][i];
        auto* pLineString = pMultiLineString->getGeometryRef(i);
        linestring_patch["coordinates"] = formatCoordinates(pLineString, latLonOrder, precision);
      }
    }
    else
    {
      std::cout << "Unknown geometry: " << geom->getGeometryType() << std::endl;
    }
  }
  catch (...)
  {
    throw Fmi::Exception::Trace(BCP, "Operation failed!");
  }
}

void bw::StoredContourQueryHandler::handleGeometryCollection(
    OGRGeometryCollection* pGeometryCollection,
    bool latLonOrder,
    unsigned int precision,
    std::vector<CTPP::CDT>& results) const
{
  try
  {
    // dig out the geometries from OGRGeometryCollection
    for (int i = 0; i < pGeometryCollection->getNumGeometries(); i++)
    {
      OGRGeometry* geom = pGeometryCollection->getGeometryRef(i);
      // dont parse empty geometry
      if (geom->IsEmpty())
        continue;

      if (geom->getGeometryType() == wkbGeometryCollection)
        handleGeometryCollection(
            reinterpret_cast<OGRGeometryCollection*>(geom), latLonOrder, precision, results);
      else
      {
        CTPP::CDT result;
        parseGeometry(geom, latLonOrder, precision, result);
        results.push_back(result);
      }
    }
  }
  catch (...)
  {
    throw Fmi::Exception::Trace(BCP, "Operation failed!");
  }
}

void bw::StoredContourQueryHandler::parseQueryResults(
    const std::vector<ContourQueryResultPtr>& query_results,
    const SmartMet::Spine::BoundingBox& bbox,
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
    targetSRS.SetAxisMappingStrategy(OAMS_TRADITIONAL_GIS_ORDER);

    // for geographic projection precision is 6 digits, for other projections 1 digit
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
    std::string origintime_timestamp = format_local_time(origintime, tzp);
    std::string modificationtime_timestamp = format_local_time(modificationtime, tzp);

    hash["proj_uri"] = proj_uri;
    hash["fmi_apikey"] = bw::QueryBase::FMI_APIKEY_SUBST;
    hash["fmi_apikey_prefix"] = bw::QueryBase::FMI_APIKEY_PREFIX_SUBST;
    hash["hostname"] = QueryBase::HOSTNAME_SUBST;
    hash["protocol"] = QueryBase::PROTOCOL_SUBST;
    hash["language"] = language;
    hash["response_timestamp"] = runtime_timestamp;

    // wfs members
    hash["wfs_members"] = CTPP::CDT(CTPP::CDT::ARRAY_VAL);

    // iterate  results
    unsigned int wfs_member_index = 0;
    for (const ContourQueryResultPtr& result_item : query_results)
    {
      Fmi::check_cancelled();

      // iterate timesteps
      for (auto& area_geom : result_item->area_geoms)
      {
        std::string geom_timestamp = format_local_time(area_geom.timestamp, tzp);

        OGRGeometryPtr geom = area_geom.geometry;

        // dont parse empty geometry
        if (geom->IsEmpty())
          continue;

        if (geom->getGeometryType() == wkbMultiPolygon || geom->getGeometryType() == wkbPolygon ||
            geom->getGeometryType() == wkbLinearRing || geom->getGeometryType() == wkbLinearRing ||
            geom->getGeometryType() == wkbLineString ||
            geom->getGeometryType() == wkbMultiLineString)
        {
          CTPP::CDT& wfs_member = hash["wfs_members"][wfs_member_index];
          wfs_member["phenomenon_time"] = geom_timestamp;
          wfs_member["analysis_time"] = origintime_timestamp;
          wfs_member["modification_time"] = modificationtime_timestamp;
          wfs_member["feature_of_interest_shape"] = bbox2string(query_bbox, targetSRS);

          CTPP::CDT& result = wfs_member["result"];
          result["timestamp"] = geom_timestamp;
          setResultHashValue(result, *result_item);

          parseGeometry(geom.get(), latLonOrder, precision, result);

          wfs_member_index++;

          parseGeometry(geom.get(), latLonOrder, precision, result);
        }
        else if (geom->getGeometryType() == wkbGeometryCollection)
        {
          std::vector<CTPP::CDT> results;
          auto* pGeometryCollection =
              reinterpret_cast<OGRGeometryCollection*>(geom.get());
          handleGeometryCollection(pGeometryCollection, latLonOrder, precision, results);

          for (const auto& res : results)
          {
            CTPP::CDT& wfs_member = hash["wfs_members"][wfs_member_index];
            wfs_member["phenomenon_time"] = geom_timestamp;
            wfs_member["analysis_time"] = origintime_timestamp;
            wfs_member["modification_time"] = modificationtime_timestamp;
            wfs_member["feature_of_interest_shape"] = bbox2string(query_bbox, targetSRS);

            CTPP::CDT& result = wfs_member["result"];
            result = res;
            result["timestamp"] = geom_timestamp;
            setResultHashValue(result, *result_item);
            wfs_member_index++;
          }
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
