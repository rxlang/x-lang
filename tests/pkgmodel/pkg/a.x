from . import b
import .b as bb
def from_a():
    return b.val() + 1 + bb.BVAL
