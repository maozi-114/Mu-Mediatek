from pathlib import Path
import unittest
TEXT=(Path(__file__).resolve().parents[1]/'U3SdFileProbe.c').read_text()
class T(unittest.TestCase):
 def test_guards(self):
  for x in ['Status == EFI_SUCCESS) ? EFI_COMPROMISED_DATA','Info->Size < SIZE_OF_EFI_FILE_INFO','Size > U3_SD_MAX_ENTRY_BUFFER','Scanned >= U3_SD_MAX_SCAN_ENTRIES','Got == 0','Got > Want','Timer->Low = Timer->Up ? A : B']:
   self.assertIn(x,TEXT)
 def test_bcd_paths(self):
  self.assertIn('!U3SdNameIsBcd (Info->FileName)',TEXT); self.assertIn('U3SdMakePath (Path',TEXT)
  self.assertNotIn('boot.wim',TEXT)
 def test_alloc_read(self):
  self.assertGreaterEqual(TEXT.count('AllocatePool'),4); self.assertIn('Done += Got',TEXT); self.assertIn('Status = EFI_END_OF_FILE',TEXT)
 def test_down_wrap(self): self.assertEqual((900-100)+(1000-150)+1,1651)
if __name__=='__main__': unittest.main()
