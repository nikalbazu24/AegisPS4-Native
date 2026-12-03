// SPDX-License-Identifier: GPL-2.0-or-later

package com.aegisps4.nativeapp.builder

import org.junit.Assert.assertEquals
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertTrue
import org.junit.Test
import java.nio.ByteBuffer
import java.nio.ByteOrder

class BuilderCoreTest {

    @Test
    fun classifyAynThorPro12Gb() {
        val profile = HardwareProfiler.classify(
            manufacturer = "AYN",
            model = "Thor Pro",
            socModel = "SM8550",
            totalRamBytes = 12L * 1024 * 1024 * 1024,
            cpuCores = 8,
            displayCount = 2,
        )
        assertTrue(profile.isAynThor)
        assertEquals(DeviceTier.THOR_PRO_12GB, profile.tier)
        assertEquals(VulkanDriverKind.MESA_TURNIP, profile.driverKind)
        assertEquals(4, profile.tier.buildWorkers)
    }

    @Test
    fun parseSyntheticParamSfo() {
        val keyTable = "APP_VER\u0000TITLE\u0000TITLE_ID\u0000".toByteArray(Charsets.UTF_8)
        val valAppVer = "01.09\u0000\u0000\u0000".toByteArray(Charsets.UTF_8)
        val valTitle = "Driveclub\u0000\u0000\u0000".toByteArray(Charsets.UTF_8)
        val valTitleId = "CUSA00093\u0000\u0000\u0000".toByteArray(Charsets.UTF_8)
        val dataTable = valAppVer + valTitle + valTitleId

        val keyTableOff = 20 + 3 * 16
        val paddedKeyLen = (keyTable.size + 3) and 3.inv()
        val dataTableOff = keyTableOff + paddedKeyLen

        val buf = ByteBuffer.allocate(dataTableOff + dataTable.size).order(ByteOrder.LITTLE_ENDIAN)
        buf.putInt(0x46535000)
        buf.putInt(0x00000101)
        buf.putInt(keyTableOff)
        buf.putInt(dataTableOff)
        buf.putInt(3)

        // Entry 0: APP_VER
        buf.putShort(0); buf.putShort(0x0204); buf.putInt(6); buf.putInt(8); buf.putInt(0)
        // Entry 1: TITLE
        buf.putShort(8); buf.putShort(0x0204); buf.putInt(10); buf.putInt(12); buf.putInt(valAppVer.size)
        // Entry 2: TITLE_ID
        buf.putShort(14); buf.putShort(0x0204); buf.putInt(10); buf.putInt(12); buf.putInt(valAppVer.size + valTitle.size)

        buf.put(keyTable)
        while (buf.position() < dataTableOff) buf.put(0)
        buf.put(dataTable)

        val meta = ParamSfoParser.parseBytes(buf.array())
        assertNotNull(meta)
        assertEquals("Driveclub", meta!!.title)
        assertEquals("CUSA00093", meta.titleId)
        assertEquals("01.09", meta.appVersion)
    }

    @Test
    fun parseBuildJsonProgressEvent() {
        val ev = BuildEventParser.parseLine(
            """{"event":"progress","stage":"compile","current":12,"total":24,"unit":"files","detail":"assembling ARM64 ELF"}"""
        )
        assertTrue(ev is RecompEvent.Progress)
        val p = ev as RecompEvent.Progress
        assertEquals("compile", p.stage)
        assertEquals(0.5f, p.fraction, 0.001f)
    }

    @Test
    fun parseTurnipMetaJson() {
        val meta = TurnipDriverManager.parseAdrenoToolsMetaJson(
            """{
              "schemaVersion": 1,
              "name": "Mesa Turnip 25.1.0-R2",
              "description": "Adreno 740 / Snapdragon 8 Gen 2",
              "author": "K11MCH1",
              "driverVersion": "25.1.0",
              "libraryName": "libvulkan_freedreno.so"
            }"""
        )
        assertNotNull(meta)
        assertEquals("Mesa Turnip 25.1.0-R2", meta!!.name)
        assertEquals("25.1.0", meta.driverVersion)
        assertEquals("libvulkan_freedreno.so", meta.libraryName)
    }

    @Test
    fun parseShadPs4PatchXml() {
        val xml = """
            <Patch>
              <TitleID><ID>CUSA03173</ID><ID>CUSA00900</ID></TitleID>
              <Metadata Name="60 FPS Unlock" AppVer="01.09" AppElf="eboot.bin" Author="illusion">
                <PatchList>
                  <Line Type="bytes" Address="0x01234560" Value="9090"/>
                  <Line Type="bytes" Address="0x01234570" Value="c3"/>
                </PatchList>
              </Metadata>
              <Metadata Name="Disable Chromatic Aberration" AppVer="01.09" AppElf="eboot.bin">
                <PatchList>
                  <Line Type="bytes" Address="0x01234600" Value="00"/>
                </PatchList>
              </Metadata>
            </Patch>
        """.trimIndent()
        val parsed = PatchKitManager.parseShadPs4PatchXml(xml, java.io.File("bloodborne.xml"))
        assertNotNull(parsed)
        assertTrue("CUSA03173" in parsed!!.titleIds)
        assertEquals(2, parsed.patches.size)
        assertEquals("60 FPS Unlock", parsed.patches[0].name)
        assertEquals(2, parsed.patches[0].lineCount)
    }
}
