"""mkpayload --gpufw (gs201 Mali CSF firmware): header check (panthor_fw.c:43-64, 829-848) and the /chosen/memory-map GPUFW property."""
import os, struct, sys, unittest
sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
from tools import adt, mkadt, mkpayload  # noqa: E402


def hdr(magic=0xC3F13A6E, minor=4, major=0, size=None, total=64):
    b = bytearray(total)
    struct.pack_into('<IBBHIII', b, 0, magic, minor, major, 0, 0x01050000, 0, total if size is None else size)
    return bytes(b)


class GpuFw(unittest.TestCase):
    def test_good_header(self):
        self.assertEqual(mkpayload.gpufw_check(hdr()), 4)

    def test_refusals(self):
        for bad, why in ((hdr(magic=1), 'magic'), (hdr(major=1), 'major'), (hdr(size=65), 'size'), (hdr(size=4), 'size'), (b'\0' * 10, 'shorter'),
                         (hdr(total=0x100001), '1 MiB')):
            with self.assertRaises(ValueError) as cm:
                mkpayload.gpufw_check(bad)
            self.assertIn(why, str(cm.exception))

    def test_real_blobs_if_present(self):
        d = os.environ.get('GPUFW_DIR') or os.path.expanduser('~/pixelios-artifacts/cheetah-fw/gpu')   # read-only, skipped when absent
        names = sorted(f for f in os.listdir(d) if f.startswith('mali_csffw')) if os.path.isdir(d) else []
        for n in names:
            with open(os.path.join(d, n), 'rb') as f:
                self.assertIn(mkpayload.gpufw_check(f.read()), (3, 4), n)

    def test_adt_property(self):
        blob = adt.serialize(mkadt.build(board='cheetah'))
        out = mkpayload.add_ramdisk_to_adt(blob, 0x8a000000, 0x46000, 'GPUFW')
        root, _ = adt.parse(out)
        mm = next(c for c in next(c for c in root.children if c.name == 'chosen').children if c.name == 'memory-map')
        self.assertEqual(struct.unpack('<2Q', mm.prop('GPUFW')), (0x8a000000, 0x46000))


if __name__ == '__main__':
    unittest.main()
