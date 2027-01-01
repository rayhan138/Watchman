# Compatibility entry point for existing local build commands.
[CmdletBinding()]
param([switch]$ReuseBuildTools)
& "$PSScriptRoot/Build-Native.ps1" -ReuseBuildTools:$ReuseBuildTools
