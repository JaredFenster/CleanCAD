"""Tendon material records. Built-in properties are illustrative engineering inputs.

Braided line properties depend on supplier, construction and preconditioning.
Replace these estimates with measured data before using a strength or stretch
report to size hardware. Saved tendons keep their own complete material record.
"""
from dataclasses import asdict, dataclass, field

from .geometry import positive


@dataclass(frozen=True)
class Material:
    name: str
    diameter: float
    ea: float
    breaking_load: float
    min_bend_radius: float
    friction: dict = field(default_factory=dict)
    creep: str = "Not characterised"
    source: str = "Illustrative values; replace with supplier or measured data"

    def __post_init__(self):
        if not self.name.strip():
            raise ValueError("material name must not be empty")
        for key in ("diameter", "ea", "breaking_load", "min_bend_radius"):
            positive(getattr(self, key), key)
        for value in self.friction.values():
            positive(value, "friction coefficient", zero=True)

    def to_dict(self):
        return asdict(self)


MATERIALS = {
    m.name: m for m in (
        Material("Dyneema 0.8", 0.8, 6000, 500, 4, {"aluminium": .08, "POM": .06, "PA12": .12, "PTFE": .04}),
        Material("Vectran 0.8", .8, 5000, 400, 4, {"aluminium": .12, "POM": .08, "PA12": .15, "PTFE": .05}),
        Material("PTFE-coated 0.8", .8, 4000, 350, 4, {"aluminium": .05, "POM": .04, "PA12": .06, "PTFE": .04}),
        Material("Stainless 7x7 0.8", .8, 16000, 400, 8, {"aluminium": .15, "POM": .1, "PA12": .15, "PTFE": .06}),
    )
}


def material(value):
    if isinstance(value, Material):
        return Material(**value.to_dict())
    if isinstance(value, str):
        return material(MATERIALS[value])
    return Material(**value)
