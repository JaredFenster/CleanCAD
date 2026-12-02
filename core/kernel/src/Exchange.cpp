#include "cc/kernel/Exchange.h"

#include "cc/kernel/Mesh.h"

#include <BinTools.hxx>
#include <BRepBndLib.hxx>
#include <BRepBuilderAPI_Copy.hxx>
#include <BRepTools.hxx>
#include <BRep_Builder.hxx>
#include <BRep_Tool.hxx>
#include <Bnd_Box.hxx>
#include <IGESControl_Controller.hxx>
#include <IGESControl_Reader.hxx>
#include <IGESControl_Writer.hxx>
#include <Interface_Static.hxx>
#include <Message.hxx>
#include <Message_Messenger.hxx>
#include <Message_PrinterOStream.hxx>
#include <Poly_Triangulation.hxx>
#include <Quantity_Color.hxx>
#include <RWStl.hxx>
#include <STEPCAFControl_Reader.hxx>
#include <STEPCAFControl_Writer.hxx>
#include <STEPControl_Reader.hxx>
#include <Standard_Failure.hxx>
#include <TDF_ChildIterator.hxx>
#include <TDF_Label.hxx>
#include <TDF_LabelSequence.hxx>
#include <TDF_Tool.hxx>
#include <TDataStd_Name.hxx>
#include <TDocStd_Document.hxx>
#include <TopExp_Explorer.hxx>
#include <TopLoc_Location.hxx>
#include <TopoDS.hxx>
#include <TopoDS_Compound.hxx>
#include <TopoDS_Face.hxx>
#include <XCAFApp_Application.hxx>
#include <XCAFDoc_ColorTool.hxx>
#include <XCAFDoc_DocumentTool.hxx>
#include <XCAFDoc_ShapeTool.hxx>

#include <miniz.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <functional>
#include <map>
#include <sstream>
#include <unordered_map>

namespace fs = std::filesystem;

namespace cc::kernel {

namespace {

std::string lower(std::string s)
{
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return char(std::tolower(c)); });
    return s;
}
std::string extensionOf(const fs::path& p)
{
    std::string e = p.extension().string();
    if (!e.empty() && e[0] == '.')
        e.erase(0, 1);
    return lower(e);
}
std::string hexColor(const Quantity_Color& c)
{
    char buf[16];
    auto byte = [](double v) { return std::clamp(int(std::lround(v * 255)), 0, 255); };
    // (OCCT's colours are linear RGB; the file's were sRGB, and that's what appearances are in.)
    Standard_Real r, g, b;
    c.Values(r, g, b, Quantity_TOC_sRGB);
    std::snprintf(buf, sizeof buf, "#%02x%02x%02x", byte(r), byte(g), byte(b));
    return buf;
}
Quantity_Color colorOf(const std::string& hex)
{
    int r = 128, g = 128, b = 128;
    if (hex.size() == 7 && hex[0] == '#')
        std::sscanf(hex.c_str() + 1, "%02x%02x%02x", &r, &g, &b);
    return Quantity_Color(r / 255.0, g / 255.0, b / 255.0, Quantity_TOC_sRGB);
}
// The bodies a shape holds: its solids; else its shells and loose faces, one body each.
void bodiesIn(const TopoDS_Shape& shape, std::vector<TopoDS_Shape>& out)
{
    bool any = false;
    for (TopExp_Explorer e(shape, TopAbs_SOLID); e.More(); e.Next()) {
        out.push_back(e.Current());
        any = true;
    }
    for (TopExp_Explorer e(shape, TopAbs_SHELL, TopAbs_SOLID); e.More(); e.Next()) {
        out.push_back(e.Current());
        any = true;
    }
    for (TopExp_Explorer e(shape, TopAbs_FACE, TopAbs_SHELL); e.More(); e.Next()) {
        out.push_back(e.Current());
        any = true;
    }
    (void)any;
}

// OCCT's readers and writers talk on stdout, which is a REPL's output here: what goes wrong comes back as an error.
void quietKernel()
{
    static const bool done = [] {
        Message::DefaultMessenger()->RemovePrinters(STANDARD_TYPE(Message_PrinterOStream));
        return true;
    }();
    (void)done;
}

// ---- STEP -------------------------------------------------------------------------------------

std::vector<ImportedBody> readStep(const fs::path& path, bool withColors)
{
    Handle(XCAFApp_Application) app = XCAFApp_Application::GetApplication();
    Handle(TDocStd_Document) doc;
    app->NewDocument("MDTV-XCAF", doc);
    STEPCAFControl_Reader reader;
    reader.SetNameMode(true);
    reader.SetColorMode(withColors);
    if (reader.ReadFile(path.string().c_str()) != IFSelect_RetDone)
        throw ExchangeError(path.filename().string() + " isn't a STEP file this can read");
    if (!reader.Transfer(doc))
        throw ExchangeError(path.filename().string() + ": nothing in it could be converted");
    Handle(XCAFDoc_ShapeTool) shapes = XCAFDoc_DocumentTool::ShapeTool(doc->Main());
    Handle(XCAFDoc_ColorTool) colors = XCAFDoc_DocumentTool::ColorTool(doc->Main());

    std::vector<ImportedBody> out;
    auto nameOf = [](const TDF_Label& l) {
        Handle(TDataStd_Name) n;
        if (l.FindAttribute(TDataStd_Name::GetID(), n)) {
            TCollection_AsciiString a(n->Get());
            return std::string(a.ToCString());
        }
        return std::string();
    };
    auto colorAt = [&](const TDF_Label& l, const TopoDS_Shape& s) -> std::optional<std::string> {
        Quantity_Color c;
        if (!withColors)
            return std::nullopt;
        if (colors->GetColor(l, XCAFDoc_ColorSurf, c) || colors->GetColor(l, XCAFDoc_ColorGen, c) ||
            colors->GetColor(s, XCAFDoc_ColorSurf, c) || colors->GetColor(s, XCAFDoc_ColorGen, c))
            return hexColor(c);
        return std::nullopt;
    };
    // Down through the assembly, each part placed where its instances put it.
    std::function<void(const TDF_Label&, const TopLoc_Location&, std::string)> walk =
        [&](const TDF_Label& label, const TopLoc_Location& at, std::string inherited) {
            TDF_Label referred = label;
            TopLoc_Location here = at;
            if (XCAFDoc_ShapeTool::IsReference(label)) {
                XCAFDoc_ShapeTool::GetReferredShape(label, referred);
                here = at * XCAFDoc_ShapeTool::GetLocation(label);
                const std::string n = nameOf(label);
                if (!n.empty())
                    inherited = n;
            }
            if (XCAFDoc_ShapeTool::IsAssembly(referred)) {
                TDF_LabelSequence kids;
                XCAFDoc_ShapeTool::GetComponents(referred, kids);
                for (int i = 1; i <= kids.Length(); ++i)
                    walk(kids(i), here, inherited);
                return;
            }
            TopoDS_Shape shape = XCAFDoc_ShapeTool::GetShape(referred);
            if (shape.IsNull())
                return;
            const std::string own = nameOf(referred);
            const std::string name = !own.empty() ? own : inherited;
            const auto color = colorAt(referred, shape);
            std::vector<TopoDS_Shape> parts;
            bodiesIn(shape, parts);
            for (size_t i = 0; i < parts.size(); ++i) {
                ImportedBody b;
                b.name = parts.size() > 1 && !name.empty() ? name + " " + std::to_string(i + 1) : name;
                b.shape = parts[i].Moved(here);
                b.color = color;
                if (auto c = colorAt(referred, parts[i]))
                    b.color = c;
                out.push_back(std::move(b));
            }
        };
    TDF_LabelSequence roots;
    shapes->GetFreeShapes(roots);
    for (int i = 1; i <= roots.Length(); ++i)
        walk(roots(i), TopLoc_Location(), std::string());
    app->Close(doc);
    return out;
}

void writeStep(const fs::path& path, const std::vector<ExportBody>& bodies)
{
    Handle(XCAFApp_Application) app = XCAFApp_Application::GetApplication();
    Handle(TDocStd_Document) doc;
    app->NewDocument("MDTV-XCAF", doc);
    Handle(XCAFDoc_ShapeTool) shapes = XCAFDoc_DocumentTool::ShapeTool(doc->Main());
    Handle(XCAFDoc_ColorTool) colors = XCAFDoc_DocumentTool::ColorTool(doc->Main());
    for (const ExportBody& b : bodies) {
        const TDF_Label l = shapes->AddShape(b.shape, false);
        if (!b.name.empty())
            TDataStd_Name::Set(l, TCollection_ExtendedString(b.name.c_str(), true));
        if (b.color)
            colors->SetColor(l, colorOf(*b.color), XCAFDoc_ColorSurf);
    }
    Interface_Static::SetCVal("write.step.schema", "AP214IS");
    Interface_Static::SetCVal("write.step.unit", "MM");
    STEPCAFControl_Writer writer;
    writer.SetNameMode(true);
    writer.SetColorMode(true);
    if (!writer.Transfer(doc, STEPControl_AsIs))
        throw ExchangeError("the model couldn't be converted to STEP");
    if (writer.Write(path.string().c_str()) != IFSelect_RetDone)
        throw ExchangeError("can't write " + path.string());
    app->Close(doc);
}

// ---- IGES -------------------------------------------------------------------------------------

std::vector<ImportedBody> readIges(const fs::path& path)
{
    IGESControl_Controller::Init();
    IGESControl_Reader reader;
    if (reader.ReadFile(path.string().c_str()) != IFSelect_RetDone)
        throw ExchangeError(path.filename().string() + " isn't an IGES file this can read");
    reader.TransferRoots();
    const TopoDS_Shape shape = reader.OneShape();
    if (shape.IsNull())
        throw ExchangeError(path.filename().string() + ": nothing in it could be converted");
    std::vector<TopoDS_Shape> parts;
    bodiesIn(shape, parts);
    std::vector<ImportedBody> out;
    for (const TopoDS_Shape& s : parts)
        out.push_back({{}, s, std::nullopt});
    return out;
}

void writeIges(const fs::path& path, const std::vector<ExportBody>& bodies)
{
    IGESControl_Controller::Init();
    IGESControl_Writer writer("MM", 1);
    for (const ExportBody& b : bodies)
        if (!writer.AddShape(b.shape))
            throw ExchangeError("the model couldn't be converted to IGES");
    writer.ComputeModel();
    if (!writer.Write(path.string().c_str()))
        throw ExchangeError("can't write " + path.string());
}

// ---- Meshes ----------------------------------------------------------------------------------

struct Triangles {
    std::vector<std::array<double, 3>> vertices;
    std::vector<std::array<int, 3>> triangles;
};

std::string readWhole(const fs::path& path)
{
    std::ifstream f(path, std::ios::binary);
    if (!f)
        throw ExchangeError("can't open " + path.string());
    std::stringstream s;
    s << f.rdbuf();
    return s.str();
}

ImportedBody fromTriangles(const fs::path& path, Triangles t, double scale, std::string name = {})
{
    if (t.triangles.empty())
        throw ExchangeError(path.filename().string() + " holds no triangles");
    if (scale != 1.0)
        for (auto& v : t.vertices)
            for (double& c : v)
                c *= scale;
    ImportedBody b;
    b.name = name.empty() ? path.stem().string() : std::move(name);
    b.shape = meshShape(t.vertices, t.triangles);
    return b;
}

// STL: binary or ASCII, told apart by whether the binary form's size adds up.
Triangles readStl(const fs::path& path)
{
    const std::string data = readWhole(path);
    Triangles t;
    if (data.size() >= 84) {
        uint32_t n = 0;
        std::memcpy(&n, data.data() + 80, 4);
        if (data.size() == 84 + size_t(n) * 50) {
            t.vertices.reserve(size_t(n) * 3);
            t.triangles.reserve(n);
            for (uint32_t i = 0; i < n; ++i) {
                const char* p = data.data() + 84 + size_t(i) * 50 + 12;
                std::array<int, 3> tri{};
                for (int k = 0; k < 3; ++k) {
                    float xyz[3];
                    std::memcpy(xyz, p + k * 12, 12);
                    tri[size_t(k)] = int(t.vertices.size());
                    t.vertices.push_back({double(xyz[0]), double(xyz[1]), double(xyz[2])});
                }
                t.triangles.push_back(tri);
            }
            return t;
        }
    }
    std::istringstream in(data);
    std::string word;
    std::array<int, 3> tri{};
    int k = 0;
    while (in >> word) {
        if (lower(word) != "vertex")
            continue;
        std::array<double, 3> v{};
        if (!(in >> v[0] >> v[1] >> v[2]))
            throw ExchangeError(path.filename().string() + ": a vertex that doesn't read");
        tri[size_t(k++)] = int(t.vertices.size());
        t.vertices.push_back(v);
        if (k == 3) {
            t.triangles.push_back(tri);
            k = 0;
        }
    }
    return t;
}

// OBJ: v and f (polygons fanned, negative and slashed indices taken).
std::vector<ImportedBody> readObj(const fs::path& path, double scale)
{
    std::ifstream in(path);
    if (!in)
        throw ExchangeError("can't open " + path.string());
    Triangles t;
    std::string line;
    while (std::getline(in, line)) {
        std::istringstream s(line);
        std::string tag;
        s >> tag;
        if (tag == "v") {
            std::array<double, 3> v{};
            s >> v[0] >> v[1] >> v[2];
            t.vertices.push_back(v);
        } else if (tag == "f") {
            std::vector<int> face;
            std::string w;
            while (s >> w) {
                const int i = std::atoi(w.c_str());
                if (i == 0)
                    continue;
                face.push_back(i < 0 ? int(t.vertices.size()) + i : i - 1);
            }
            for (size_t k = 2; k < face.size(); ++k)
                t.triangles.push_back({face[0], face[k - 1], face[k]});
        }
    }
    for (const auto& tri : t.triangles)
        for (int i : tri)
            if (i < 0 || i >= int(t.vertices.size()))
                throw ExchangeError(path.filename().string() + ": a face refers to a vertex that isn't there");
    std::vector<ImportedBody> out;
    out.push_back(fromTriangles(path, std::move(t), scale));
    return out;
}

// 3MF's XML is simple and regular: scanning for its elements is all it takes.
std::string attribute(const std::string& text, size_t from, size_t to, const char* name)
{
    const std::string key = std::string(" ") + name + "=\"";
    const size_t at = text.find(key, from);
    if (at == std::string::npos || at >= to)
        return {};
    const size_t start = at + key.size();
    const size_t end = text.find('"', start);
    return end == std::string::npos ? std::string() : text.substr(start, end - start);
}

std::vector<ImportedBody> read3mf(const fs::path& path, double scale)
{
    mz_zip_archive zip{};
    if (!mz_zip_reader_init_file(&zip, path.string().c_str(), 0))
        throw ExchangeError(path.filename().string() + " isn't a 3MF file");
    std::string model;
    const int count = int(mz_zip_reader_get_num_files(&zip));
    for (int i = 0; i < count; ++i) {
        mz_zip_archive_file_stat st;
        if (!mz_zip_reader_file_stat(&zip, mz_uint(i), &st))
            continue;
        const std::string name = lower(st.m_filename);
        if (name.size() > 6 && name.substr(name.size() - 6) == ".model") {
            size_t size = 0;
            void* data = mz_zip_reader_extract_to_heap(&zip, mz_uint(i), &size, 0);
            if (data) {
                model.assign(static_cast<const char*>(data), size);
                mz_free(data);
            }
            break;
        }
    }
    mz_zip_reader_end(&zip);
    if (model.empty())
        throw ExchangeError(path.filename().string() + " holds no model");

    double unit = 1.0;
    const std::string units = attribute(model, 0, model.find('>', model.find("<model")), "unit");
    if (units == "inch")
        unit = 25.4;
    else if (units == "centimeter")
        unit = 10;
    else if (units == "meter")
        unit = 1000;
    else if (units == "micron")
        unit = 0.001;
    else if (units == "foot")
        unit = 304.8;

    std::vector<ImportedBody> out;
    size_t pos = 0;
    int counter = 0;
    while ((pos = model.find("<object", pos)) != std::string::npos) {
        const size_t tag = model.find('>', pos);
        const size_t end = model.find("</object>", pos);
        if (tag == std::string::npos || end == std::string::npos)
            break;
        const std::string name = attribute(model, pos, tag, "name");
        Triangles t;
        for (size_t v = model.find("<vertex", pos); v != std::string::npos && v < end; v = model.find("<vertex", v + 7)) {
            const size_t close = model.find('>', v);
            t.vertices.push_back({std::atof(attribute(model, v, close, "x").c_str()), std::atof(attribute(model, v, close, "y").c_str()),
                                  std::atof(attribute(model, v, close, "z").c_str())});
        }
        for (size_t v = model.find("<triangle", pos); v != std::string::npos && v < end; v = model.find("<triangle", v + 9)) {
            const size_t close = model.find('>', v);
            t.triangles.push_back({std::atoi(attribute(model, v, close, "v1").c_str()), std::atoi(attribute(model, v, close, "v2").c_str()),
                                   std::atoi(attribute(model, v, close, "v3").c_str())});
        }
        pos = end + 9;
        if (t.triangles.empty())
            continue;
        for (const auto& tri : t.triangles)
            for (int i : tri)
                if (i < 0 || i >= int(t.vertices.size()))
                    throw ExchangeError(path.filename().string() + ": a triangle refers to a vertex that isn't there");
        ++counter;
        out.push_back(fromTriangles(path, std::move(t), unit * scale, name.empty() ? path.stem().string() + (counter > 1 ? " " + std::to_string(counter) : "") : name));
    }
    if (out.empty())
        throw ExchangeError(path.filename().string() + " holds no triangles");
    return out;
}

// What's written: one mesh per body.
struct OutMesh {
    std::string name;
    std::shared_ptr<const MeshData> mesh;
};
std::vector<OutMesh> tessellated(const std::vector<ExportBody>& bodies, const ExportOptions& o)
{
    std::vector<OutMesh> out;
    for (const ExportBody& b : bodies) {
        TessellationParams p;
        p.parallel = true;
        p.angularDeflection = o.angularDeflection;
        if (o.linearDeflection > 0) {
            p.linearDeflection = o.linearDeflection;
        } else {
            Bnd_Box box;
            BRepBndLib::Add(b.shape, box);
            p.linearDeflection = box.IsVoid() ? 0.1 : std::max(1e-3, std::sqrt(box.SquareExtent()) / 1000);
        }
        // (A copy: the export's fine triangulation isn't to replace what the view has.)
        const TopoDS_Shape copy = isMeshShape(b.shape) ? b.shape : BRepBuilderAPI_Copy(b.shape, true, false).Shape();
        out.push_back({b.name, std::make_shared<const MeshData>(tessellate(copy, p))});
    }
    return out;
}

void writeStl(const fs::path& path, const std::vector<OutMesh>& meshes, const ExportOptions& o)
{
    std::ofstream f(path, std::ios::binary);
    if (!f)
        throw ExchangeError("can't write " + path.string());
    auto normal = [](const float* a, const float* b, const float* c, float* n) {
        const float u[3] = {b[0] - a[0], b[1] - a[1], b[2] - a[2]}, v[3] = {c[0] - a[0], c[1] - a[1], c[2] - a[2]};
        n[0] = u[1] * v[2] - u[2] * v[1];
        n[1] = u[2] * v[0] - u[0] * v[2];
        n[2] = u[0] * v[1] - u[1] * v[0];
        const float l = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
        if (l > 0)
            for (int i = 0; i < 3; ++i)
                n[i] /= l;
    };
    const float s = float(o.scale);
    if (o.binary) {
        char header[80] = "CleanCAD";
        f.write(header, 80);
        uint32_t count = 0;
        for (const OutMesh& m : meshes)
            count += uint32_t(m.mesh->indices.size() / 3);
        f.write(reinterpret_cast<const char*>(&count), 4);
        for (const OutMesh& m : meshes)
            for (size_t i = 0; i + 2 < m.mesh->indices.size(); i += 3) {
                float p[3][3];
                for (int k = 0; k < 3; ++k) {
                    const auto& v = m.mesh->vertices[m.mesh->indices[i + size_t(k)]];
                    p[k][0] = v.px * s, p[k][1] = v.py * s, p[k][2] = v.pz * s;
                }
                float n[3] = {0, 0, 0};
                normal(p[0], p[1], p[2], n);
                f.write(reinterpret_cast<const char*>(n), 12);
                f.write(reinterpret_cast<const char*>(p), 36);
                const uint16_t attr = 0;
                f.write(reinterpret_cast<const char*>(&attr), 2);
            }
    } else {
        f << "solid CleanCAD\n";
        for (const OutMesh& m : meshes)
            for (size_t i = 0; i + 2 < m.mesh->indices.size(); i += 3) {
                float p[3][3];
                for (int k = 0; k < 3; ++k) {
                    const auto& v = m.mesh->vertices[m.mesh->indices[i + size_t(k)]];
                    p[k][0] = v.px * s, p[k][1] = v.py * s, p[k][2] = v.pz * s;
                }
                float n[3] = {0, 0, 0};
                normal(p[0], p[1], p[2], n);
                f << "facet normal " << n[0] << ' ' << n[1] << ' ' << n[2] << "\n outer loop\n";
                for (int k = 0; k < 3; ++k)
                    f << "  vertex " << p[k][0] << ' ' << p[k][1] << ' ' << p[k][2] << "\n";
                f << " endloop\nendfacet\n";
            }
        f << "endsolid CleanCAD\n";
    }
    if (!f)
        throw ExchangeError("writing " + path.string() + " failed");
}

// Vertices along a body's seams come once per face: the same point, one number, so a printer sees it closed.
struct Welded {
    std::vector<std::array<float, 3>> vertices;
    std::vector<std::array<uint32_t, 3>> triangles;
};
Welded welded(const MeshData& m)
{
    Welded w;
    std::map<std::array<float, 3>, uint32_t> at;
    std::vector<uint32_t> map(m.vertices.size());
    for (size_t i = 0; i < m.vertices.size(); ++i) {
        const auto& v = m.vertices[i];
        const std::array<float, 3> p{v.px, v.py, v.pz};
        const auto [it, fresh] = at.emplace(p, uint32_t(w.vertices.size()));
        if (fresh)
            w.vertices.push_back(p);
        map[i] = it->second;
    }
    for (size_t i = 0; i + 2 < m.indices.size(); i += 3) {
        const std::array<uint32_t, 3> t{map[m.indices[i]], map[m.indices[i + 1]], map[m.indices[i + 2]]};
        if (t[0] != t[1] && t[1] != t[2] && t[0] != t[2])
            w.triangles.push_back(t);
    }
    return w;
}

void writeObj(const fs::path& path, const std::vector<OutMesh>& meshes, const ExportOptions& o)
{
    std::ofstream f(path);
    if (!f)
        throw ExchangeError("can't write " + path.string());
    f << "# CleanCAD\n";
    size_t base = 1;
    for (const OutMesh& m : meshes) {
        const Welded w = welded(*m.mesh);
        f << "o " << (m.name.empty() ? "body" : m.name) << "\n";
        for (const auto& v : w.vertices)
            f << "v " << v[0] * o.scale << ' ' << v[1] * o.scale << ' ' << v[2] * o.scale << "\n";
        for (const auto& t : w.triangles)
            f << "f " << t[0] + base << ' ' << t[1] + base << ' ' << t[2] + base << "\n";
        base += w.vertices.size();
    }
    if (!f)
        throw ExchangeError("writing " + path.string() + " failed");
}

std::string xmlEscaped(const std::string& s)
{
    std::string out;
    for (char c : s) {
        switch (c) {
        case '&': out += "&amp;"; break;
        case '<': out += "&lt;"; break;
        case '>': out += "&gt;"; break;
        case '"': out += "&quot;"; break;
        default: out += c;
        }
    }
    return out;
}

void write3mf(const fs::path& path, const std::vector<OutMesh>& meshes, const ExportOptions& o)
{
    std::ostringstream model;
    model << "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
          << "<model unit=\"millimeter\" xml:lang=\"en-US\" xmlns=\"http://schemas.microsoft.com/3dmanufacturing/core/2015/02\">\n<resources>\n";
    int id = 1;
    for (const OutMesh& m : meshes) {
        const Welded w = welded(*m.mesh);
        model << "<object id=\"" << id++ << "\" type=\"model\" name=\"" << xmlEscaped(m.name) << "\"><mesh><vertices>\n";
        for (const auto& v : w.vertices)
            model << "<vertex x=\"" << v[0] * o.scale << "\" y=\"" << v[1] * o.scale << "\" z=\"" << v[2] * o.scale << "\"/>\n";
        model << "</vertices><triangles>\n";
        for (const auto& t : w.triangles)
            model << "<triangle v1=\"" << t[0] << "\" v2=\"" << t[1] << "\" v3=\"" << t[2] << "\"/>\n";
        model << "</triangles></mesh></object>\n";
    }
    model << "</resources>\n<build>\n";
    for (int i = 1; i < id; ++i)
        model << "<item objectid=\"" << i << "\"/>\n";
    model << "</build>\n</model>\n";

    static const char types[] =
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<Types xmlns=\"http://schemas.openxmlformats.org/package/2006/content-types\">"
        "<Default Extension=\"rels\" ContentType=\"application/vnd.openxmlformats-package.relationships+xml\"/>"
        "<Default Extension=\"model\" ContentType=\"application/vnd.ms-package.3dmanufacturing-3dmodel+xml\"/></Types>\n";
    static const char rels[] =
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">"
        "<Relationship Target=\"/3D/3dmodel.model\" Id=\"rel0\" Type=\"http://schemas.microsoft.com/3dmanufacturing/2013/01/3dmodel\"/></Relationships>\n";
    const std::string text = model.str();
    mz_zip_archive zip{};
    if (!mz_zip_writer_init_file(&zip, path.string().c_str(), 0))
        throw ExchangeError("can't write " + path.string());
    const bool ok = mz_zip_writer_add_mem(&zip, "[Content_Types].xml", types, sizeof types - 1, MZ_DEFAULT_COMPRESSION) &&
                    mz_zip_writer_add_mem(&zip, "_rels/.rels", rels, sizeof rels - 1, MZ_DEFAULT_COMPRESSION) &&
                    mz_zip_writer_add_mem(&zip, "3D/3dmodel.model", text.data(), text.size(), MZ_DEFAULT_COMPRESSION) &&
                    mz_zip_writer_finalize_archive(&zip);
    mz_zip_writer_end(&zip);
    if (!ok)
        throw ExchangeError("writing " + path.string() + " failed");
}

// ---- Base64 ----------------------------------------------------------------------------------

const char kB64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

std::string toBase64(const unsigned char* data, size_t n)
{
    std::string out;
    out.reserve((n + 2) / 3 * 4);
    for (size_t i = 0; i < n; i += 3) {
        const uint32_t v = uint32_t(data[i]) << 16 | (i + 1 < n ? uint32_t(data[i + 1]) << 8 : 0) | (i + 2 < n ? uint32_t(data[i + 2]) : 0);
        out += kB64[v >> 18 & 63];
        out += kB64[v >> 12 & 63];
        out += i + 1 < n ? kB64[v >> 6 & 63] : '=';
        out += i + 2 < n ? kB64[v & 63] : '=';
    }
    return out;
}
std::vector<unsigned char> fromBase64(const std::string& s)
{
    static const auto table = [] {
        std::array<int, 256> t{};
        t.fill(-1);
        for (int i = 0; i < 64; ++i)
            t[size_t(static_cast<unsigned char>(kB64[i]))] = i;
        return t;
    }();
    std::vector<unsigned char> out;
    out.reserve(s.size() / 4 * 3);
    uint32_t v = 0;
    int bits = 0;
    for (const char c : s) {
        const int d = table[size_t(static_cast<unsigned char>(c))];
        if (d < 0)
            continue;
        v = v << 6 | uint32_t(d);
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out.push_back((v >> bits) & 255);
        }
    }
    return out;
}

} // namespace

std::vector<std::string> importExtensions() { return {"step", "stp", "iges", "igs", "brep", "stl", "obj", "3mf"}; }
std::vector<std::string> exportExtensions() { return {"step", "stp", "iges", "igs", "brep", "stl", "obj", "3mf"}; }

TopoDS_Shape meshShape(const std::vector<std::array<double, 3>>& vertices, const std::vector<std::array<int, 3>>& triangles)
{
    // Weld: within a millionth of the size (an STL's triangles each bring their own three).
    double lo[3] = {1e300, 1e300, 1e300}, hi[3] = {-1e300, -1e300, -1e300};
    for (const auto& v : vertices)
        for (int k = 0; k < 3; ++k) {
            lo[k] = std::min(lo[k], v[size_t(k)]);
            hi[k] = std::max(hi[k], v[size_t(k)]);
        }
    const double size = std::max({hi[0] - lo[0], hi[1] - lo[1], hi[2] - lo[2], 1e-9});
    const double cell = size * 1e-6;
    std::map<std::array<int64_t, 3>, int> at;
    std::vector<std::array<double, 3>> unique;
    std::vector<int> map(vertices.size());
    for (size_t i = 0; i < vertices.size(); ++i) {
        const auto& v = vertices[i];
        const std::array<int64_t, 3> key{int64_t(std::llround((v[0] - lo[0]) / cell)), int64_t(std::llround((v[1] - lo[1]) / cell)),
                                         int64_t(std::llround((v[2] - lo[2]) / cell))};
        const auto [it, fresh] = at.emplace(key, int(unique.size()));
        if (fresh)
            unique.push_back(v);
        map[i] = it->second;
    }
    std::vector<std::array<int, 3>> kept;
    kept.reserve(triangles.size());
    for (const auto& t : triangles) {
        const std::array<int, 3> m{map[size_t(t[0])], map[size_t(t[1])], map[size_t(t[2])]};
        if (m[0] != m[1] && m[1] != m[2] && m[0] != m[2])
            kept.push_back(m);
    }
    if (kept.empty())
        throw ExchangeError("the mesh has no triangles with area");
    Handle(Poly_Triangulation) tri = new Poly_Triangulation(int(unique.size()), int(kept.size()), false);
    for (size_t i = 0; i < unique.size(); ++i)
        tri->SetNode(int(i) + 1, gp_Pnt(unique[i][0], unique[i][1], unique[i][2]));
    for (size_t i = 0; i < kept.size(); ++i)
        tri->SetTriangle(int(i) + 1, Poly_Triangle(kept[i][0] + 1, kept[i][1] + 1, kept[i][2] + 1));
    TopoDS_Face face;
    BRep_Builder().MakeFace(face, tri);
    return face;
}

std::vector<ImportedBody> importFile(const fs::path& path, const ImportOptions& options)
{
    if (!fs::exists(path))
        throw ExchangeError("no file " + path.string());
    quietKernel();
    const std::string ext = extensionOf(path);
    try {
        std::vector<ImportedBody> out;
        if (ext == "step" || ext == "stp") {
            out = readStep(path, options.colors);
        } else if (ext == "iges" || ext == "igs") {
            out = readIges(path);
        } else if (ext == "brep") {
            TopoDS_Shape s;
            BRep_Builder bb;
            if (!BRepTools::Read(s, path.string().c_str(), bb) || s.IsNull())
                throw ExchangeError(path.filename().string() + " isn't a BREP file this can read");
            std::vector<TopoDS_Shape> parts;
            bodiesIn(s, parts);
            for (const TopoDS_Shape& p : parts)
                out.push_back({{}, p, std::nullopt});
        } else if (ext == "stl") {
            out.push_back(fromTriangles(path, readStl(path), options.scale));
        } else if (ext == "obj") {
            out = readObj(path, options.scale);
        } else if (ext == "3mf") {
            out = read3mf(path, options.scale);
        } else {
            throw ExchangeError("can't read ." + ext + " files");
        }
        if (out.empty())
            throw ExchangeError(path.filename().string() + " holds nothing to bring in");
        return out;
    } catch (const Standard_Failure& e) {
        throw ExchangeError(path.filename().string() + ": " + (e.GetMessageString() ? e.GetMessageString() : "the kernel couldn't read it"));
    }
}

StepAssembly readStepAssembly(const fs::path& path, bool withColors)
{
    if (!fs::exists(path))
        throw ExchangeError("no file " + path.string());
    const std::string ext = extensionOf(path);
    if (ext != "step" && ext != "stp")
        throw ExchangeError("only a STEP file comes in as an assembly (" + path.filename().string() + ")");
    quietKernel();
    try {
        Handle(XCAFApp_Application) app = XCAFApp_Application::GetApplication();
        Handle(TDocStd_Document) doc;
        app->NewDocument("MDTV-XCAF", doc);
        STEPCAFControl_Reader reader;
        reader.SetNameMode(true);
        reader.SetColorMode(withColors);
        if (reader.ReadFile(path.string().c_str()) != IFSelect_RetDone)
            throw ExchangeError(path.filename().string() + " isn't a STEP file this can read");
        if (!reader.Transfer(doc))
            throw ExchangeError(path.filename().string() + ": nothing in it could be converted");
        Handle(XCAFDoc_ShapeTool) shapes = XCAFDoc_DocumentTool::ShapeTool(doc->Main());
        Handle(XCAFDoc_ColorTool) colors = XCAFDoc_DocumentTool::ColorTool(doc->Main());
        auto nameOf = [](const TDF_Label& l) {
            Handle(TDataStd_Name) n;
            if (l.FindAttribute(TDataStd_Name::GetID(), n)) {
                TCollection_AsciiString a(n->Get());
                return std::string(a.ToCString());
            }
            return std::string();
        };
        auto colorAt = [&](const TDF_Label& l, const TopoDS_Shape& s) -> std::optional<std::string> {
            Quantity_Color c;
            if (!withColors)
                return std::nullopt;
            if (colors->GetColor(l, XCAFDoc_ColorSurf, c) || colors->GetColor(l, XCAFDoc_ColorGen, c) ||
                colors->GetColor(s, XCAFDoc_ColorSurf, c) || colors->GetColor(s, XCAFDoc_ColorGen, c))
                return hexColor(c);
            return std::nullopt;
        };
        auto matrix = [](const TopLoc_Location& at) {
            const gp_Trsf t = at.Transformation();
            std::array<double, 12> m{};
            for (int r = 1; r <= 3; ++r)
                for (int c = 1; c <= 4; ++c)
                    m[size_t((r - 1) * 4 + c - 1)] = t.Value(r, c);
            return m;
        };
        StepAssembly out;
        std::map<std::string, int> byLabel;   // a product's label entry -> its index
        std::function<int(const TDF_Label&)> product = [&](const TDF_Label& referred) -> int {
            TCollection_AsciiString entry;
            TDF_Tool::Entry(referred, entry);
            const std::string key(entry.ToCString());
            if (const auto it = byLabel.find(key); it != byLabel.end())
                return it->second;
            const int index = int(out.products.size());
            byLabel[key] = index;
            out.products.emplace_back();
            out.products[size_t(index)].name = nameOf(referred);
            if (XCAFDoc_ShapeTool::IsAssembly(referred)) {
                out.products[size_t(index)].assembly = true;
                TDF_LabelSequence kids;
                XCAFDoc_ShapeTool::GetComponents(referred, kids);
                std::vector<StepInstance> children;
                for (int i = 1; i <= kids.Length(); ++i) {
                    TDF_Label target;
                    if (!XCAFDoc_ShapeTool::GetReferredShape(kids(i), target))
                        continue;
                    StepInstance inst;
                    inst.product = product(target);
                    inst.name = nameOf(kids(i));
                    inst.transform = matrix(XCAFDoc_ShapeTool::GetLocation(kids(i)));
                    children.push_back(std::move(inst));
                }
                out.products[size_t(index)].children = std::move(children);   // (products may have grown: index, not a reference)
                return index;
            }
            const TopoDS_Shape shape = XCAFDoc_ShapeTool::GetShape(referred);
            if (shape.IsNull())
                return index;
            const std::string name = out.products[size_t(index)].name;
            const auto color = colorAt(referred, shape);
            std::vector<TopoDS_Shape> parts;
            bodiesIn(shape, parts);
            std::vector<ImportedBody> bodies;
            for (size_t i = 0; i < parts.size(); ++i) {
                ImportedBody b;
                b.name = parts.size() > 1 && !name.empty() ? name + " " + std::to_string(i + 1) : name;
                b.shape = parts[i];
                b.color = color;
                if (parts.size() > 1) {
                    TDF_Label sub;   // (a body named on its own: writeStepAssembly's sub-shapes)
                    if (shapes->FindSubShape(referred, parts[i], sub)) {
                        if (const std::string own = nameOf(sub); !own.empty())
                            b.name = own;
                        Quantity_Color c;
                        if (withColors && (colors->GetColor(sub, XCAFDoc_ColorSurf, c) || colors->GetColor(sub, XCAFDoc_ColorGen, c)))
                            b.color = hexColor(c);
                    }
                }
                if (auto c = colorAt(referred, parts[i]))
                    b.color = c;
                bodies.push_back(std::move(b));
            }
            out.products[size_t(index)].bodies = std::move(bodies);
            return index;
        };
        TDF_LabelSequence roots;
        shapes->GetFreeShapes(roots);
        for (int i = 1; i <= roots.Length(); ++i) {
            TDF_Label target = roots(i);
            StepInstance inst;
            if (XCAFDoc_ShapeTool::IsReference(roots(i))) {
                XCAFDoc_ShapeTool::GetReferredShape(roots(i), target);
                inst.name = nameOf(roots(i));
                inst.transform = matrix(XCAFDoc_ShapeTool::GetLocation(roots(i)));
            }
            inst.product = product(target);
            out.roots.push_back(std::move(inst));
        }
        app->Close(doc);
        if (out.roots.empty())
            throw ExchangeError(path.filename().string() + " holds nothing to bring in");
        return out;
    } catch (const Standard_Failure& e) {
        throw ExchangeError(path.filename().string() + ": " + (e.GetMessageString() ? e.GetMessageString() : "the kernel couldn't read it"));
    }
}

void writeStepAssembly(const fs::path& path, const StepAssembly& a)
{
    if (a.roots.empty())
        throw ExchangeError("nothing to export");
    quietKernel();
    fs::path tmp = path;
    tmp.replace_filename(path.stem().string() + ".tmp" + path.extension().string());
    try {
        Handle(XCAFApp_Application) app = XCAFApp_Application::GetApplication();
        Handle(TDocStd_Document) doc;
        app->NewDocument("MDTV-XCAF", doc);
        Handle(XCAFDoc_ShapeTool) shapes = XCAFDoc_DocumentTool::ShapeTool(doc->Main());
        Handle(XCAFDoc_ColorTool) colors = XCAFDoc_DocumentTool::ColorTool(doc->Main());
        const auto setName = [](const TDF_Label& l, const std::string& n) {
            if (!n.empty())
                TDataStd_Name::Set(l, TCollection_ExtendedString(n.c_str(), true));
        };
        const auto location = [](const std::array<double, 12>& m) {
            gp_Trsf t;
            t.SetValues(m[0], m[1], m[2], m[3], m[4], m[5], m[6], m[7], m[8], m[9], m[10], m[11]);
            return TopLoc_Location(t);
        };
        std::vector<TDF_Label> labels(a.products.size());
        std::vector<char> made(a.products.size(), 0);
        std::function<TDF_Label(int)> label = [&](int p) -> TDF_Label {
            if (p < 0 || size_t(p) >= a.products.size())
                throw ExchangeError("an instance of a product that isn't there");
            if (made[size_t(p)] == 1)
                return labels[size_t(p)];
            if (made[size_t(p)] == 2)
                throw ExchangeError("a product holds itself");
            made[size_t(p)] = 2;
            const StepProduct& product = a.products[size_t(p)];
            TDF_Label l;
            if (product.assembly) {
                l = shapes->NewShape();
                for (const StepInstance& c : product.children) {
                    const TDF_Label child = label(c.product);
                    const TDF_Label placed = shapes->AddComponent(l, child, location(c.transform));
                    setName(placed, c.name);
                }
            } else {
                TopoDS_Shape shape;
                if (product.bodies.size() == 1) {
                    shape = product.bodies[0].shape;
                } else {
                    TopoDS_Compound all;
                    BRep_Builder bb;
                    bb.MakeCompound(all);
                    for (const ImportedBody& b : product.bodies)
                        bb.Add(all, b.shape);
                    shape = all;
                }
                l = shapes->AddShape(shape, false);
                // Each body's own name and colour on its sub-shape (one body: on the part).
                for (const ImportedBody& b : product.bodies) {
                    TDF_Label at = l;
                    if (product.bodies.size() > 1) {
                        at = shapes->AddSubShape(l, b.shape);
                        if (at.IsNull())
                            continue;
                        setName(at, b.name);
                    }
                    if (b.color)
                        colors->SetColor(at, colorOf(*b.color), XCAFDoc_ColorSurf);
                }
            }
            setName(l, product.name);
            labels[size_t(p)] = l;
            made[size_t(p)] = 1;
            return l;
        };
        for (const StepInstance& r : a.roots)
            label(r.product);
        shapes->UpdateAssemblies();
        Interface_Static::SetCVal("write.step.schema", "AP214IS");
        Interface_Static::SetCVal("write.step.unit", "MM");
        STEPCAFControl_Writer writer;
        writer.SetNameMode(true);
        writer.SetColorMode(true);
        if (!writer.Transfer(doc, STEPControl_AsIs))
            throw ExchangeError("the model couldn't be converted to STEP");
        if (writer.Write(tmp.string().c_str()) != IFSelect_RetDone)
            throw ExchangeError("can't write " + path.string());
        app->Close(doc);
    } catch (const Standard_Failure& e) {
        std::error_code ec;
        fs::remove(tmp, ec);
        throw ExchangeError(std::string("STEP: ") + (e.GetMessageString() ? e.GetMessageString() : "the kernel couldn't write it"));
    }
    std::error_code ec;
    fs::rename(tmp, path, ec);
    if (ec) {
        fs::remove(tmp, ec);
        throw ExchangeError("can't write " + path.string());
    }
}

void exportFile(const fs::path& path, const std::vector<ExportBody>& bodies, const ExportOptions& options)
{
    if (bodies.empty())
        throw ExchangeError("nothing to export");
    const std::string ext = extensionOf(path);
    fs::path tmp = path;
    tmp.replace_filename(path.stem().string() + ".tmp" + path.extension().string());
    quietKernel();
    const bool brepKind = ext == "step" || ext == "stp" || ext == "iges" || ext == "igs" || ext == "brep";
    if (brepKind)
        for (const ExportBody& b : bodies)
            if (isMeshShape(b.shape))
                throw ExchangeError((b.name.empty() ? std::string("a body") : b.name) + " is a mesh: export it as STL, OBJ or 3MF, or convert it first");
    try {
        if (ext == "step" || ext == "stp") {
            writeStep(tmp, bodies);
        } else if (ext == "iges" || ext == "igs") {
            writeIges(tmp, bodies);
        } else if (ext == "brep") {
            TopoDS_Compound all;
            BRep_Builder bb;
            bb.MakeCompound(all);
            for (const ExportBody& b : bodies)
                bb.Add(all, b.shape);
            if (!BRepTools::Write(all, tmp.string().c_str()))
                throw ExchangeError("can't write " + path.string());
        } else if (ext == "stl" || ext == "obj" || ext == "3mf") {
            const auto meshes = tessellated(bodies, options);
            if (ext == "stl")
                writeStl(tmp, meshes, options);
            else if (ext == "obj")
                writeObj(tmp, meshes, options);
            else
                write3mf(tmp, meshes, options);
        } else {
            throw ExchangeError("can't write ." + ext + " files");
        }
    } catch (const Standard_Failure& e) {
        std::error_code ec;
        fs::remove(tmp, ec);
        throw ExchangeError(std::string("the export failed: ") + (e.GetMessageString() ? e.GetMessageString() : "in the kernel"));
    } catch (...) {
        std::error_code ec;
        fs::remove(tmp, ec);
        throw;
    }
    std::error_code ec;
    fs::rename(tmp, path, ec);
    if (ec) {
        fs::remove(tmp, ec);
        throw ExchangeError("can't replace " + path.string());
    }
}

std::string shapeToBlob(const TopoDS_Shape& shape)
{
    if (isMeshShape(shape)) {
        // A mesh: "M" + its vertices and triangles (OCCT's binary form drops a face with no surface's triangles
        // only by option, and this is smaller).
        std::vector<double> nodes;
        std::vector<int32_t> tris;
        std::vector<int32_t> counts;
        for (TopExp_Explorer e(shape, TopAbs_FACE); e.More(); e.Next()) {
            TopLoc_Location loc;
            const Handle(Poly_Triangulation) t = BRep_Tool::Triangulation(TopoDS::Face(e.Current()), loc);
            if (t.IsNull())
                continue;
            counts.push_back(t->NbNodes());
            counts.push_back(t->NbTriangles());
            const gp_Trsf at = loc.Transformation();
            for (int i = 1; i <= t->NbNodes(); ++i) {
                const gp_Pnt p = t->Node(i).Transformed(at);
                nodes.push_back(p.X());
                nodes.push_back(p.Y());
                nodes.push_back(p.Z());
            }
            for (int i = 1; i <= t->NbTriangles(); ++i) {
                int a, b, c;
                t->Triangle(i).Get(a, b, c);
                tris.push_back(a);
                tris.push_back(b);
                tris.push_back(c);
            }
        }
        std::string raw;
        const uint32_t nc = uint32_t(counts.size());
        raw.append(reinterpret_cast<const char*>(&nc), 4);
        raw.append(reinterpret_cast<const char*>(counts.data()), counts.size() * 4);
        raw.append(reinterpret_cast<const char*>(nodes.data()), nodes.size() * 8);
        raw.append(reinterpret_cast<const char*>(tris.data()), tris.size() * 4);
        mz_ulong size = mz_compressBound(mz_ulong(raw.size()));
        std::vector<unsigned char> packed(size);
        if (mz_compress(packed.data(), &size, reinterpret_cast<const unsigned char*>(raw.data()), mz_ulong(raw.size())) != MZ_OK)
            throw ExchangeError("the mesh couldn't be stored");
        const uint64_t rawSize = raw.size();
        std::string framed(reinterpret_cast<const char*>(&rawSize), 8);
        framed.append(reinterpret_cast<const char*>(packed.data()), size);
        return "M" + toBase64(reinterpret_cast<const unsigned char*>(framed.data()), framed.size());
    }
    std::ostringstream out(std::ios::binary);
    BinTools::Write(shape, out, false, false, BinTools_FormatVersion_CURRENT);
    const std::string raw = out.str();
    mz_ulong size = mz_compressBound(mz_ulong(raw.size()));
    std::vector<unsigned char> packed(size);
    if (mz_compress(packed.data(), &size, reinterpret_cast<const unsigned char*>(raw.data()), mz_ulong(raw.size())) != MZ_OK)
        throw ExchangeError("the shape couldn't be stored");
    const uint64_t rawSize = raw.size();
    std::string framed(reinterpret_cast<const char*>(&rawSize), 8);
    framed.append(reinterpret_cast<const char*>(packed.data()), size);
    return "B" + toBase64(reinterpret_cast<const unsigned char*>(framed.data()), framed.size());
}

TopoDS_Shape shapeFromBlob(const std::string& blob)
{
    if (blob.size() < 2)
        throw ExchangeError("a stored shape that's empty");
    const std::vector<unsigned char> framed = fromBase64(blob.substr(1));
    if (framed.size() < 8)
        throw ExchangeError("a stored shape that's cut short");
    uint64_t rawSize = 0;
    std::memcpy(&rawSize, framed.data(), 8);
    std::string raw(size_t(rawSize), '\0');
    mz_ulong size = mz_ulong(rawSize);
    if (mz_uncompress(reinterpret_cast<unsigned char*>(raw.data()), &size, framed.data() + 8, mz_ulong(framed.size() - 8)) != MZ_OK)
        throw ExchangeError("a stored shape that won't unpack");
    if (blob[0] == 'M') {
        size_t at = 0;
        uint32_t nc = 0;
        std::memcpy(&nc, raw.data(), 4);
        at += 4;
        std::vector<int32_t> counts(nc);
        std::memcpy(counts.data(), raw.data() + at, size_t(nc) * 4);
        at += size_t(nc) * 4;
        TopoDS_Compound all;
        BRep_Builder bb;
        bb.MakeCompound(all);
        int faces = 0;
        std::vector<std::pair<int, int>> sizes;
        for (size_t i = 0; i + 1 < counts.size(); i += 2)
            sizes.push_back({counts[i], counts[i + 1]});
        size_t nodeBytes = 0;
        for (const auto& s : sizes)
            nodeBytes += size_t(s.first) * 24;
        const char* nodes = raw.data() + at;
        const char* tris = nodes + nodeBytes;
        TopoDS_Shape only;
        for (const auto& s : sizes) {
            Handle(Poly_Triangulation) t = new Poly_Triangulation(s.first, s.second, false);
            for (int i = 1; i <= s.first; ++i) {
                double p[3];
                std::memcpy(p, nodes, 24);
                nodes += 24;
                t->SetNode(i, gp_Pnt(p[0], p[1], p[2]));
            }
            for (int i = 1; i <= s.second; ++i) {
                int32_t v[3];
                std::memcpy(v, tris, 12);
                tris += 12;
                t->SetTriangle(i, Poly_Triangle(v[0], v[1], v[2]));
            }
            TopoDS_Face face;
            bb.MakeFace(face, t);
            bb.Add(all, face);
            only = face;
            ++faces;
        }
        return faces == 1 ? only : TopoDS_Shape(all);
    }
    std::istringstream in(raw, std::ios::binary);
    TopoDS_Shape shape;
    BinTools::Read(shape, in);
    if (shape.IsNull())
        throw ExchangeError("a stored shape that won't read");
    return shape;
}

} // namespace cc::kernel
