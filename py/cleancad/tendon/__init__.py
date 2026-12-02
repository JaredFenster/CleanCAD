"""Tendon routes, geometry and mechanism analyses. Distances mm, angles deg, forces N."""
from .geometry import solve, Segment, Solution
from .materials import Material, MATERIALS
from .model import (Tendon, create, get, all_tendons, anchor, free, eyelet, wrap, capstan,
                    group, pair, import_routes, export_routes)
from .display import snapshot, length_reference, length_display, length_changes
from .analysis import Table, clearance, sweep, jacobian, joint_excursion
from .generators import roller, post_kit, capstan_part, termination
from .statics import tension, force_balance, endpoint_force, antagonist_check
from .outputs import cut_list, routing_card, routing_cards, prebuild
