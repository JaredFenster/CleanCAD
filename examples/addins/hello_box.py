"""An add-in that makes a coloured block in a new design, in one undo step."""
import cleancad as cc


COMMAND = "example_hello_box"


def make_box():
    """Create and show a 40 x 24 x 8 mm example part."""
    design = cc.Design("Example Block", show=False)
    with design.transaction("Make example block"):
        design.box("Block", 40, 24, 8)
        design.appearance("Body1", "#3896cb")
    cc.app.show(design)
    cc.app.fit()


def run(context):
    """Add the example command to the Utilities tab."""
    cc.app.add_command(COMMAND, "Example Block", make_box, group="Examples")


def stop(context):
    """Remove the command; designs made by it remain open."""
    cc.app.remove_command(COMMAND)
