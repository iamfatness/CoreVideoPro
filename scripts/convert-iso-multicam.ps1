# Convert an already recorded CoreVideo take without touching its media or original edit.
[CmdletBinding()]
param([Parameter(Mandatory, Position=0)][string]$Timeline)
$ErrorActionPreference = 'Stop'
$inputFile = Get-Item -LiteralPath $Timeline
$destination = Join-Path $inputFile.DirectoryName 'Program multicam.fcpxml'
$temporary = Join-Path $inputFile.DirectoryName ([IO.Path]::GetRandomFileName())
$settings = [System.Xml.XmlReaderSettings]::new()
$settings.DtdProcessing = [System.Xml.DtdProcessing]::Ignore
$settings.XmlResolver = $null
$transform = [System.Xml.Xsl.XslCompiledTransform]::new()
$transform.Load((Join-Path $PSScriptRoot '../native/resources/iso-multicam.xsl'))
$reader = [System.Xml.XmlReader]::Create($inputFile.FullName, $settings)
try {
    $stream = [IO.File]::Open($temporary, [IO.FileMode]::CreateNew)
    try { $transform.Transform($reader, $null, $stream) } finally { $stream.Dispose() }
    [IO.File]::Move($temporary, $destination)
    Write-Output $destination
} finally {
    $reader.Dispose()
    if (Test-Path -LiteralPath $temporary) { Remove-Item -LiteralPath $temporary }
}
