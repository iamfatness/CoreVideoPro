<?xml version="1.0" encoding="UTF-8"?>
<xsl:stylesheet version="1.0" xmlns:xsl="http://www.w3.org/1999/XSL/Transform">
  <xsl:output method="xml" encoding="UTF-8" indent="yes" omit-xml-declaration="yes"/>
  <xsl:strip-space elements="*"/>
  <xsl:variable name="project" select="/fcpxml/library/event/project"/>
  <xsl:variable name="name" select="concat($project/@name, ' (multicam)')"/>
  <xsl:key name="assets" match="resources/asset" use="@id"/>

  <xsl:template match="/">
    <xsl:if test="not(fcpxml/resources/asset[@id='pgm']) or not(fcpxml/resources/asset[starts-with(@id, 'iso') and @hasVideo='1']) or not($project/sequence/spine/clip)">
      <xsl:message terminate="yes">Select a CoreVideo Program cuts.fcpxml with at least one recorded ISO.</xsl:message>
    </xsl:if>
    <fcpxml version="1.9">
      <resources>
        <xsl:copy-of select="fcpxml/resources/*"/>
        <media id="angles" name="{$name}">
          <multicam format="{$project/sequence/@format}" tcStart="0s" tcFormat="NDF">
            <!-- Recording filenames carry the operator's ISO number. Keep cameras
                 first in that order and offer the as-aired composite as the last angle. -->
            <xsl:for-each select="fcpxml/resources/asset[@hasVideo='1']">
              <xsl:sort select="@id='pgm'"/>
              <xsl:sort select="media-rep/@src"/>
              <mc-angle angleID="angle-{@id}">
                <xsl:attribute name="name">
                  <xsl:choose>
                    <xsl:when test="@id='pgm'">Program (as aired)</xsl:when>
                    <xsl:otherwise><xsl:value-of select="concat(position(), ' - ', @name)"/></xsl:otherwise>
                  </xsl:choose>
                </xsl:attribute>
                <asset-clip ref="{@id}" offset="0s" start="{@start}" duration="{@duration}" srcEnable="video"/>
              </mc-angle>
            </xsl:for-each>
          </multicam>
        </media>
      </resources>
      <library><event name="CoreVideo ISO recording"><project name="{$name}">
        <sequence>
          <xsl:copy-of select="$project/sequence/@*"/>
          <spine>
            <xsl:for-each select="$project/sequence/spine/clip">
              <xsl:if test="not(key('assets',video/@ref)[@hasVideo='1'])">
                <xsl:message terminate="yes">A live cut references missing video.</xsl:message>
              </xsl:if>
              <mc-clip ref="angles" name="{$name}">
                <xsl:copy-of select="@offset|@start|@duration"/>
                <mc-source angleID="angle-{video/@ref}" srcEnable="video"/>
                <!-- Keep the continuous Program mix connected at its original
                     offset, independent of every video angle selection. -->
                <xsl:copy-of select="clip[audio]"/>
              </mc-clip>
            </xsl:for-each>
          </spine>
        </sequence>
      </project></event></library>
    </fcpxml>
  </xsl:template>
</xsl:stylesheet>
