"""A stand-in for the part of Fusion's API that cleancad/fusion_exporter.py reads, written from Autodesk's documentation: enough to run the exporter's
own logic (units, the timeline walk, the rollTo order, the fall back to STEP) with no Fusion. It says nothing about whether Fusion itself behaves so."""
import math
import sys
import types


class Thing:
    objectType = "adsk::core::Base"

    def __init__(self, **kw):
        self.__dict__.update(kw)


class Coll:
    def __init__(self, items=()):
        self.items = list(items)

    @property
    def count(self):
        return len(self.items)

    def item(self, i):
        return self.items[i]


def of(kind, **kw):
    t = Thing(**kw)
    t.objectType = "adsk::fusion::" + kind
    return t


_serial = [0]


def token():
    _serial[0] += 1
    return "tok%d" % _serial[0]


def P(x, y, z=0.0):
    return Thing(x=float(x), y=float(y), z=float(z))


def sketch_point(x, y, fixed=False):
    return of("SketchPoint", geometry=P(x, y), isFixed=fixed, entityToken=token(), worldGeometry=P(x, y), connectedEntities=Coll([1]))


def param(name, expression, value, unit="mm"):
    return of("ModelParameter", name=name, expression=expression, value=value, unit=unit)


def line(a, b, construction=False):
    return of("SketchLine", startSketchPoint=a, endSketchPoint=b, isConstruction=construction, entityToken=token(), isReference=False)


def circle(c, r):
    return of("SketchCircle", centerSketchPoint=c, radius=r, isConstruction=False, entityToken=token(), isReference=False)


def arc(c, start, end, r):
    a0 = math.atan2(start.geometry.y - c.geometry.y, start.geometry.x - c.geometry.x)
    a1 = math.atan2(end.geometry.y - c.geometry.y, end.geometry.x - c.geometry.x)
    if a1 < a0:
        a1 += 2 * math.pi
    geometry = of("Arc2D", center=c.geometry, radius=r, startAngle=0.0, endAngle=a1 - a0, referenceVector=P(math.cos(a0), math.sin(a0)))
    return of("SketchArc", centerSketchPoint=c, startSketchPoint=start, endSketchPoint=end, radius=r, geometry=geometry, isConstruction=False, entityToken=token(), isReference=False)


class Transform:
    def __init__(self, origin=(0, 0, 0), x=(1, 0, 0), y=(0, 1, 0), z=(0, 0, 1)):
        self.c = (P(*origin), P(*x), P(*y), P(*z))

    def getAsCoordinateSystem(self):
        return self.c

    def asArray(self):
        o, x, y, z = self.c
        return [x.x, y.x, z.x, o.x, x.y, y.y, z.y, o.y, x.z, y.z, z.z, o.z, 0, 0, 0, 1]


def make_sketch(name, points, lines=(), circles=(), arcs=(), constraints=(), dimensions=(), transform=None):
    curves = of("SketchCurves", sketchLines=Coll(lines), sketchCircles=Coll(circles), sketchArcs=Coll(arcs), sketchEllipses=Coll(), sketchFittedSplines=Coll(),
                sketchFixedSplines=Coll(), sketchConicCurves=Coll(), sketchEllipticalArcs=Coll())
    return of("Sketch", name=name, sketchCurves=curves, sketchPoints=Coll(points), geometricConstraints=Coll(constraints), sketchDimensions=Coll(dimensions),
              transform=transform or Transform(), referencePlane=Thing(name="XY Plane"), sketchTexts=Coll(), parentComponent=Thing(name="Root"))


def profile(sketch, area_cm2, cx, cy):
    return of("Profile", parentSketch=sketch, areaProperties=lambda: Thing(area=area_cm2, centroid=P(cx, cy)))


def edge(kind, a=None, b=None, center=None, radius=None, length=0.0, mid=None):
    if kind == "Circle3D":
        g = of(kind, center=P(*center), radius=radius)
        va = vb = None
    else:
        g = of(kind)
        va, vb = Thing(geometry=P(*a)), Thing(geometry=P(*b))
    evaluator = Thing(getParameterExtents=lambda: (True, 0.0, 1.0), getPointAtParameter=lambda t: (True, P(*(mid or (0, 0, 0)))))
    return of("BRepEdge", geometry=g, startVertex=va, endVertex=vb, length=length, evaluator=evaluator)


class TimelineItem(Thing):
    isGroup = False
    isSuppressed = False

    def __init__(self, entity, name, timeline, after_bodies=None, error=None):
        super().__init__()
        self.entity = entity
        self.name = name
        self.timeline = timeline
        self.after_bodies = after_bodies
        self.rolls = []

    def rollTo(self, before):
        self.rolls.append(before)
        self.timeline.rolls.append((self.name, before))
        self.timeline.current = self
        self.timeline.markerPosition = self.timeline.items.index(self) + (0 if before else 1)


class Timeline(Coll):
    def __init__(self, items=()):
        super().__init__(items)
        self.markerPosition = len(self.items)
        self.rolls = []
        self.current = None


class ExportManager:
    def __init__(self, design):
        self.design = design
        self.written = []

    def createSTEPExportOptions(self, path, component):
        return Thing(path=path, component=component)

    def execute(self, options):
        # The body this design says is there at the marker: a real STEP, written by the test's hook.
        self.design.write_step(options.path)
        self.written.append(options.path)
        return True


def body(name, volume_cm3, area_cm2=1.0):
    return of("BRepBody", name=name, volume=volume_cm3, area=area_cm2, parentComponent=Thing(name="Root"))


class Root(Thing):
    """The root component: its bRepBodies are those of the last item before the marker that says what they are (none: none)."""
    objectType = "adsk::fusion::Component"

    def __init__(self, design, name):
        super().__init__(name=name, allOccurrences=Coll(), occurrences=Coll())
        self.design = design

    @property
    def bRepBodies(self):
        tl = self.design.timeline
        for it in reversed(tl.items[:tl.markerPosition]):
            if it.after_bodies is not None:
                return Coll(it.after_bodies)
        return Coll()


class Design(Thing):
    objectType = "adsk::fusion::Design"
    designType = 1

    def __init__(self, name, user_params, write_step):
        super().__init__()
        self.timeline = Timeline()
        self.userParameters = Coll(user_params)
        self.exportManager = ExportManager(self)
        self.write_step = write_step
        self.rootComponent = Root(self, name)

    @staticmethod
    def cast(x):
        return x

    def add(self, entity, name, after_bodies=None):
        """after_bodies: the bodies there with the marker just after this item (what bRepBodies says then)."""
        it = TimelineItem(entity, name, self.timeline, after_bodies)
        self.timeline.items.append(it)
        self.timeline.markerPosition = len(self.timeline.items)
        return it


# ---- Assemblies: occurrences, referenced designs and their own documents (docs: Occurrence, DataFile, Documents.open)

def data_file(name, id_=None, version=1):
    return of("DataFile", name=name, id=id_ or "urn:" + name, versionNumber=version, parentProject=Thing(name="Project"),
              parentFolder=Thing(name="Folder"))


class FakeDocument(Thing):
    """A document: its design, whether it's a tab of its own (isVisible), and whether close() was called."""
    objectType = "adsk::core::Document"

    def __init__(self, df, design, visible=False):
        super().__init__(dataFile=df, isVisible=visible, closed=None)
        self.design = design
        self.products = Thing(itemByProductType=lambda kind: self.design if kind == "DesignProductType" else None)

    def close(self, save_changes):
        self.closed = bool(save_changes)
        return True


class Documents(Coll):
    """app.documents: what's loaded, and open(dataFile, visible), which hands out the design registered for that file (its own
    document: its occurrences where its own joints put them)."""

    def __init__(self):
        super().__init__()
        self.designs = {}      # dataFile id -> the design as it is opened on its own
        self.opened = []

    def open(self, df, visible=True):
        design = self.designs.get(df.id)
        if design is None:
            return None
        doc = FakeDocument(df, design, visible)
        self.items.append(doc)
        self.opened.append(doc)
        return doc


APP = Thing(activeProduct=None, documents=Documents())


def own_design(occurrences):
    """A referenced design as opened on its own: its root's occurrences (each placed relative to that root)."""
    d = Thing(rootComponent=Thing(occurrences=Coll(occurrences)), computed=0)

    def compute():
        d.computed += 1
        return True

    d.computeAll = compute
    return d


def occurrence(name, component, transform=None, children=(), df=None, grounded=False, prefix=""):
    """An occurrence as the assembly sees it (a proxy): full path, transform2 (as the assembly reads it: may be stale inside a
    referenced design), childOccurrences, and, for a referenced design, component.parentDesign.parentDocument.dataFile."""
    comp = Thing(name=component, parentDesign=Thing(parentDocument=Thing(dataFile=df)))
    o = of("Occurrence", name=name, component=comp, transform2=transform or Transform(), isGrounded=grounded,
           isReferencedComponent=df is not None, fullPathName=prefix + "+" + name if prefix else name,
           assemblyContext=None, childOccurrences=Coll())
    o.childOccurrences = Coll([c(o.fullPathName) if callable(c) else c for c in children])
    return o


def install():
    """Puts `adsk`, `adsk.core` and `adsk.fusion` where `import` finds them."""
    adsk = types.ModuleType("adsk")
    core = types.ModuleType("adsk.core")
    fusion = types.ModuleType("adsk.fusion")
    adsk.core = core
    adsk.fusion = fusion
    fusion.FeatureOperations = Thing(JoinFeatureOperation=0, CutFeatureOperation=1, IntersectFeatureOperation=2, NewBodyFeatureOperation=3, NewComponentFeatureOperation=4)
    fusion.FeatureExtentTypes = Thing(OneSideFeatureExtentType=0, TwoSidesFeatureExtentType=1, SymmetricFeatureExtentType=2)
    fusion.DimensionOrientations = Thing(AlignedDimensionOrientation=0, HorizontalDimensionOrientation=1, VerticalDimensionOrientation=2)
    fusion.DesignTypes = Thing(DirectDesignType=0, ParametricDesignType=1)
    fusion.HoleTypes = Thing(SimpleHoleType=0, CounterboreHoleType=1, CountersinkHoleType=2)
    fusion.Design = Design
    fusion.TimelineGroup = Thing(cast=lambda x: x)
    APP.documents = Documents()
    core.Application = Thing(get=lambda: APP)
    sys.modules["adsk"] = adsk
    sys.modules["adsk.core"] = core
    sys.modules["adsk.fusion"] = fusion
