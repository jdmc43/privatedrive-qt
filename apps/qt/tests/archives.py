#!/usr/bin/env python3
"""archives.py <folder>: a zip archive (Takeout.zip) and a mailbox (Inbox.mbox)
for the archives scenario, from the fixture's own files there."""
import base64, os, sys, zipfile

at = sys.argv[1]
pdf = open(os.path.join(os.path.dirname(at), "docs", "paper.pdf"), "rb").read()
picture = base64.b64encode(open(os.path.join(at, "forest.png"), "rb").read()).decode()
mail = f"""From 1@xxx Tue Mar 05 10:00:00 +0000 2024
From: =?UTF-8?Q?Zo=C3=AB?= <zoe@example.com>
To: me@example.com
Subject: The menu
Date: Tue, 5 Mar 2024 10:00:00 +0000
MIME-Version: 1.0
Content-Type: multipart/mixed; boundary=b

--b
Content-Type: text/html; charset=utf-8

<p>Have a <b>look</b>.</p><img src="https://track.invalid/x.gif"><img src="cid:tree"><a href="https://example.invalid/really">a link</a>
--b
Content-Type: application/pdf; name="menu.pdf"
Content-Transfer-Encoding: base64
Content-Disposition: attachment; filename="menu.pdf"

{base64.b64encode(pdf).decode()}
--b
Content-Type: image/png; name="tree.png"
Content-Transfer-Encoding: base64
Content-Disposition: inline
Content-ID: <tree>

{picture}
--b--

From 2@xxx Wed Apr 10 09:30:00 +0000 2024
From: bob@example.com
Subject: Plain words
Date: Wed, 10 Apr 2024 09:30:00 +0000

Only text here.
"""
open(os.path.join(at, "Inbox.mbox"), "w").write(mail)
with zipfile.ZipFile(os.path.join(at, "Takeout.zip"), "w", zipfile.ZIP_DEFLATED) as z:
    z.writestr("Mail/All.mbox", mail)
    z.write(os.path.join(at, "forest.png"), "Photos/forest.png")
    z.write(os.path.join(at, "clip.mp4"), "Photos/clip.mp4")
    z.writestr("read me.txt", "inside the zip\n" * 1000)
