#include "XmlParser.h"
#include "XmlEntityResolver.h"
#include "XmlError.h"
#include "XmlErrorHandler.h"
#include "XmlUtils.h"
#include <boost/archive/text_iarchive.hpp>
#include <boost/archive/text_oarchive.hpp>
#include <boost/serialization/map.hpp>
#include <macgyver/Exception.h>
#include <macgyver/TypeName.h>
#include <xercesc/framework/LocalFileInputSource.hpp>
#include <xercesc/framework/MemBufInputSource.hpp>
#include <xercesc/framework/XMLGrammarPoolImpl.hpp>
#include <xercesc/util/BinFileInputStream.hpp>
#include <cstring>
#include <fstream>
#include <iostream>
#include <string>
#include <utility>

namespace SmartMet
{
namespace Plugin
{
namespace WFS
{
namespace Xml
{
Parser::Parser(bool stop_on_error, xercesc::XMLGrammarPool *grammar_pool)
    : xercesc::XercesDOMParser(nullptr, xercesc::XMLPlatformUtils::fgMemoryManager, grammar_pool),
      error_handler(new XmlErrorHandler(stop_on_error))
{
  try
  {
    // Enable XML namespace handling
    setDoNamespaces(true);

    // Always do schema validation
    setValidationScheme(xercesc::XercesDOMParser::Val_Always);

    // Do not continue on fatal error
    setExitOnFirstFatalError(true);

    // setValidationConstraintFatal(true);

    setDoSchema(true);
    setLoadSchema(true);
    setHandleMultipleImports(true);

    // Do not parse schemas each time but keep already parsed schemas
    // from earlier parsed XML documents. This is much faster
    useCachedGrammarInParse(true);

    // Cannot save grammars to locked pool
    // cacheGrammarFromParse(true);

    // Security hardening against XXE (arbitrary local file read / SSRF) and
    // entity-expansion (billion laughs) denial of service. WFS 2.0 requests are
    // plain XML and never contain a DOCTYPE, so reject any document that carries
    // one. This alone blocks both external-entity injection and internal
    // entity-expansion bombs, since both require a DOCTYPE.
    setDisallowDoctype(true);

    // Defence in depth: never resolve external entities/DTDs through the default
    // resolver, do not load external DTD subsets, and do not materialise entity
    // reference nodes.
    setDisableDefaultEntityResolution(true);
    setLoadExternalDTD(false);
    setCreateEntityReferenceNodes(false);

    // Cap entity expansion as an additional safeguard.
    security_manager.reset(new xercesc::SecurityManager);
    security_manager->setEntityExpansionLimit(1000);
    setSecurityManager(security_manager.get());

    setErrorHandler(error_handler.get());
  }
  catch (...)
  {
    throw Fmi::Exception::Trace(BCP, "Operation failed!");
  }
}

Parser::~Parser() = default;

std::shared_ptr<xercesc::DOMDocument> Parser::parse_file(
    const std::string &file_name, Parser::root_element_cb_t root_element_cb)
{
  try
  {
    auto fn = to_xmlch(file_name.c_str());
    xercesc::LocalFileInputSource input(fn.get());
    return parse_input(input, std::move(root_element_cb));
  }
  catch (const XmlError&)
  {
    throw;
  }
  catch (...)
  {
    throw Fmi::Exception::Trace(BCP, "Operation failed!");
  }
}

std::shared_ptr<xercesc::DOMDocument> Parser::parse_string(
    const std::string &xml_data,
    const std::string &doc_id,
    Parser::root_element_cb_t root_element_cb)
{
  try
  {
    check_nesting_depth(xml_data);
    xercesc::MemBufInputSource input(
        (const XMLByte *)xml_data.c_str(), xml_data.length(), doc_id.c_str());
    return parse_input(input, std::move(root_element_cb));
  }
  catch (const XmlError&)
  {
    throw;
  }
  catch (...)
  {
    throw Fmi::Exception::Trace(BCP, "Operation failed!");
  }
}

std::shared_ptr<xercesc::DOMDocument> Parser::parse_input(const xercesc::InputSource& input,
                                                          Parser::root_element_cb_t root_element_cb)
{
  try
  {
    error_handler->resetErrors();

    this->root_element_cb = std::move(root_element_cb);
    this->parse(input);

    // Verify that there are no errors. Throw an exception otherwise
    error_handler->check_errors("XML parser failed");

    std::shared_ptr<xercesc::DOMDocument> result(this->adoptDocument());
    return result;
  }
  catch (XmlError& error)
  {
    // Not converted to Fmi::Exception: the callers catch XmlError to report the errors of an
    // XML request (PluginImpl::parse_xml_request) and to log invalid responses
    if (error.get_messages().empty())
      error.add_messages(error_handler->get_messages());
    throw;
  }
  catch (...)
  {
    throw Fmi::Exception::Trace(BCP, "Operation failed!");
  }
}

std::list<std::string> Parser::get_messages() const
{
  try
  {
    return error_handler->get_messages();
  }
  catch (...)
  {
    throw Fmi::Exception::Trace(BCP, "Operation failed!");
  }
}

void Parser::startElement(const xercesc::XMLElementDecl &elemDecl,
                          const unsigned int uriId,
                          const XMLCh *const prefixName,
                          const xercesc::RefVectorOf<xercesc::XMLAttr> &attrList,
                          const XMLSize_t attrCount,
                          const bool isEmpty,
                          const bool isRoot)
{
  try
  {
    if (isRoot)
    {
      using SmartMet::Plugin::WFS::Xml::to_string;
      RootElemInfo root_info;
      const auto *qname = elemDecl.getElementName();
      root_info.prefix = to_string(prefixName);  // qname->getPrefix());
      root_info.nqname = to_string(qname->getLocalPart());
      const std::string name =
          (root_info.prefix.empty() ? std::string("") : root_info.prefix + ":") + root_info.nqname;
      for (int i = 0; i < (int)attrCount; i++)
      {
        const xercesc::XMLAttr *attr = attrList.elementAt(i);
        const std::string attr_name = to_string(attr->getQName());
        const std::string attr_value = to_string(attr->getValue());
        root_info.attr_map[attr_name] = attr_value;
      }

      std::string xmlns_name = std::string("xmlns");
      if (!root_info.prefix.empty())
        xmlns_name = xmlns_name + ":" + root_info.prefix;

      // std::cout << "@@@ name='" << name << "'\n"
      //          << "@@@ local_name='" << root_info.nqname << "'\n"
      //          << "@@@ base_name='" << to_string(elemDecl.getBaseName()) << "'\n"
      //          << "@@@ prefix='" << root_info.prefix << "'\n"
      //          << "@@@ xmlns attr name='" << xmlns_name << "'" << std::endl;

      if (root_info.attr_map.count(xmlns_name) > 0 and root_element_cb)
      {
        root_info.ns_uri = root_info.attr_map[xmlns_name];
        root_element_cb(root_info);
      }
    }

    inherited::startElement(elemDecl, uriId, prefixName, attrList, attrCount, isEmpty, isRoot);
  }
  catch (...)
  {
    throw Fmi::Exception::Trace(BCP, "Operation failed!");
  }
}

ParserMT::ParserMT(const std::string &grammar_pool_file_name, bool stop_on_error)
    : grammar_pool_file_name(grammar_pool_file_name), stop_on_error(stop_on_error)
    , entity_resolver(new EntityResolver)
{
  try
  {
    grammar_pool.reset(new xercesc::XMLGrammarPoolImpl);
    try
    {
      xercesc::BinFileInputStream input(grammar_pool_file_name.c_str());
      grammar_pool->deserializeGrammars(&input);
      grammar_pool->lockPool();
    }
    catch (const xercesc::XMLException &err)
    {
      std::cerr << METHOD_NAME << ": failed to read Xerces-C grammar pool dump file '"
                << grammar_pool_file_name << "': C++ exception type is '"
                << Fmi::get_type_name(&err) << "', message '"
                << to_opt_string(err.getMessage()).first << "'" << std::endl;

      throw Fmi::Exception::Trace(BCP, "Operation failed!");
    }
  }
  catch (...)
  {
    throw Fmi::Exception::Trace(BCP, "Operation failed!");
  }
}

ParserMT::~ParserMT() = default;

Parser *ParserMT::get()
{
  try
  {
    Parser *parser = t_parser.get();
    if (parser == nullptr)
    {
      t_parser.reset(new Parser(stop_on_error, grammar_pool.get()));
      parser = t_parser.get();
    }

    if (entity_resolver and not parser->getXMLEntityResolver())
      parser->setXMLEntityResolver(entity_resolver.get());

    return parser;
  }
  catch (...)
  {
    throw Fmi::Exception::Trace(BCP, "Operation failed!");
  }
}

void ParserMT::load_schema_cache(const std::string &file_name)
{
  try
  {
    std::ifstream input;
    input.exceptions(std::ios::failbit | std::ios::badbit);
    input.open(file_name.c_str());
    boost::archive::text_iarchive ia(input);
    ia >> *entity_resolver;
  }
  catch (...)
  {
    throw Fmi::Exception::Trace(BCP, "Operation failed!");
  }
}

void ParserMT::enable_schema_download(const std::string& httpProxy, const std::string& noProxy)
{
  entity_resolver->init_schema_download(httpProxy, noProxy);
}

void ParserMT::dump_schema_cache(std::ostream& os)
{
  entity_resolver->merge_downloaded_schemas();
  boost::archive::text_oarchive oa(os);
  oa << *entity_resolver;
}

void check_nesting_depth(const std::string &xml, std::size_t max_depth)
{
  const auto skip_past = [&xml](std::size_t pos, const char *end) -> std::size_t
  {
    const auto i = xml.find(end, pos);
    return (i == std::string::npos ? xml.size() : i + std::strlen(end));
  };

  std::size_t depth = 0;
  std::size_t pos = 0;
  const std::size_t n = xml.size();
  while ((pos = xml.find('<', pos)) != std::string::npos)
  {
    if (xml.compare(pos, 4, "<!--") == 0)
      pos = skip_past(pos + 4, "-->");
    else if (xml.compare(pos, 9, "<![CDATA[") == 0)
      pos = skip_past(pos + 9, "]]>");
    else if (xml.compare(pos, 2, "<?") == 0)
      pos = skip_past(pos + 2, "?>");
    else if (xml.compare(pos, 2, "<!") == 0)
    {
      // DOCTYPE, possibly with an internal subset in brackets
      int brackets = 0;
      for (pos += 2; pos < n; ++pos)
      {
        const char ch = xml[pos];
        if (ch == '[')
          ++brackets;
        else if (ch == ']')
          --brackets;
        else if (ch == '>' && brackets <= 0)
          break;
      }
      ++pos;
    }
    else if (xml.compare(pos, 2, "</") == 0)
    {
      if (depth > 0)
        --depth;
      pos = skip_past(pos + 2, ">");
    }
    else
    {
      // Start tag: find its end outside quoted attribute values
      char quote = 0;
      char prev = 0;
      for (++pos; pos < n; ++pos)
      {
        const char ch = xml[pos];
        if (quote != 0)
        {
          if (ch == quote)
            quote = 0;
        }
        else if (ch == '"' || ch == '\'')
          quote = ch;
        else if (ch == '>')
          break;
        prev = ch;
      }
      ++pos;
      if (prev != '/' && ++depth > max_depth)
        throw XmlError("The XML elements are nested deeper than " + std::to_string(max_depth) +
                           " levels",
                       XmlError::FATAL_ERROR);
    }
  }
}

std::shared_ptr<xercesc::DOMDocument> str2xmldom(const std::string &src,
                                                   const std::string &doc_id)
{
  try
  {
    xercesc::XercesDOMParser parser;
    XmlErrorHandler error_handler(true);
    parser.setDoNamespaces(true);
    parser.setValidationScheme(xercesc::XercesDOMParser::Val_Never);
    // parser.setExitOnFirstFatalError(true);

    // Security hardening against XXE / entity-expansion attacks (see Parser ctor).
    xercesc::SecurityManager security_manager;
    security_manager.setEntityExpansionLimit(1000);
    parser.setSecurityManager(&security_manager);
    parser.setDisallowDoctype(true);
    parser.setDisableDefaultEntityResolution(true);
    parser.setLoadExternalDTD(false);
    parser.setCreateEntityReferenceNodes(false);

    parser.setErrorHandler(&error_handler);

    xercesc::MemBufInputSource input((const XMLByte *)src.c_str(), src.length(), doc_id.c_str());

    try
    {
      parser.parse(input);
    }
    catch (XmlError &error)
    {
      // Add messages to the exception object if an exception
      // has been thrown while parsing and messages are not yet added
      if (error.get_messages().empty())
      {
        error.add_messages(error_handler.get_messages());
      }
      throw Fmi::Exception::Trace(BCP, "XML error!");
    }

    // Verify that parse succeeded and throw XmlError otherwise
    error_handler.check_errors("XML parser failed");

    std::shared_ptr<xercesc::DOMDocument> result(parser.adoptDocument());
    return result;
  }
  catch (...)
  {
    throw Fmi::Exception::Trace(BCP, "Operation failed!");
  }
}

}  // namespace Xml
}  // namespace WFS
}  // namespace Plugin
}  // namespace SmartMet
