# SPDX-License-Identifier: GPL-3.0-or-later
import os
import tempfile
import unittest
import xml.etree.ElementTree as ET

from kestrel_ui.kodi_web_port import move_port


class KodiWebPort(unittest.TestCase):
    def setUp(self):
        d = tempfile.TemporaryDirectory()
        self.addCleanup(d.cleanup)
        self.dir = os.path.join(d.name, "userdata")
        self.file = os.path.join(self.dir, "guisettings.xml")

    def write(self, text):
        os.makedirs(self.dir, exist_ok=True)
        with open(self.file, "w") as f:
            f.write(text)

    def settings(self):
        return {e.get("id"): (e.text, e.get("default")) for e in ET.parse(self.file).getroot()}

    def test_new_kodi(self):
        self.assertTrue(move_port(self.dir))
        self.assertEqual(self.settings(), {"services.webserverport": ("8081", None)})
        self.assertFalse(move_port(self.dir))  # once

    def test_kodis_own_port_moves_and_the_rest_stays(self):
        self.write('<settings version="2"><setting id="services.webserver">true</setting>'
                   '<setting id="services.webserverport" default="true">8080</setting></settings>')
        self.assertTrue(move_port(self.dir))
        self.assertEqual(self.settings(), {"services.webserver": ("true", None),
                                           "services.webserverport": ("8081", None)})
        self.assertTrue(os.path.exists(self.file + ".before-kestrel"))

    def test_a_chosen_port_stays(self):
        text = '<settings version="2"><setting id="services.webserverport">9000</setting></settings>'
        self.write(text)
        self.assertFalse(move_port(self.dir))
        with open(self.file) as f:
            self.assertEqual(f.read(), text)

    def test_a_broken_file_is_left_alone(self):
        self.write("<settings")
        with self.assertRaises(ET.ParseError):
            move_port(self.dir)
        with open(self.file) as f:
            self.assertEqual(f.read(), "<settings")


if __name__ == "__main__":
    unittest.main()
