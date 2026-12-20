# Fails when the committed Engine/SDK/PhantomCore.h differs from what GenerateCoreHeader.ps1 makes from the feature
# headers today. Line endings are not compared (the index keeps LF, a Windows checkout CRLF).
# Fix: build Engine/SDK/PhantomCore.vcxproj (or run the generator) and commit the header.
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
$committed = Join-Path $root 'Engine/SDK/PhantomCore.h'
$fresh = Join-Path ([IO.Path]::GetTempPath()) ("PhantomCore-{0}.h" -f [Guid]::NewGuid())
try {
    & (Join-Path $root 'Engine/SDK/GenerateCoreHeader.ps1') -RepositoryRoot $root -OutputPath $fresh
    $expected = [IO.File]::ReadAllText($fresh).Replace("`r`n", "`n")
    $actual = [IO.File]::ReadAllText($committed).Replace("`r`n", "`n")
    if ($expected -cne $actual) {
        Write-Output 'Engine/SDK/PhantomCore.h is not the generated header. Rebuild Engine/SDK/PhantomCore.vcxproj and commit it.'
        exit 1
    }
    Write-Output 'Engine/SDK/PhantomCore.h matches the feature headers.'
}
finally {
    Remove-Item -LiteralPath $fresh -ErrorAction SilentlyContinue
}
