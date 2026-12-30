# Packs the extension for VS Code with the compiler in it. A .vsix is a zip file with a manifest.
# cmake -DROOT=... -DCOMPILER=... -DPLATFORM=... -DOUT=... -P vsix.cmake
file(READ ${ROOT}/vscode/package.json PACKAGE)
foreach(FIELD name displayName description publisher version license vscode)
  string(REGEX MATCH "\"${FIELD}\": \"([^\"]*)\"" FOUND "${PACKAGE}")
  set(${FIELD} "${CMAKE_MATCH_1}")
endforeach()

set(STAGE ${OUT}/vsix)
file(REMOVE_RECURSE ${STAGE})
file(COPY ${ROOT}/vscode/ DESTINATION ${STAGE}/extension PATTERN .DS_Store EXCLUDE)
file(COPY ${ROOT}/prelude.bri ${ROOT}/LANGUAGE.md DESTINATION ${STAGE}/extension)
file(COPY ${COMPILER} DESTINATION ${STAGE}/extension/bin)
configure_file(${ROOT}/WHATSNEW.md ${STAGE}/extension/CHANGELOG.md COPYONLY)
configure_file(${ROOT}/LICENSE ${STAGE}/extension/LICENSE.txt COPYONLY)

file(WRITE "${STAGE}/[Content_Types].xml" [[<?xml version="1.0" encoding="utf-8"?>
<Types xmlns="http://schemas.openxmlformats.org/package/2006/content-types">
  <Default Extension=".json" ContentType="application/json"/>
  <Default Extension=".vsixmanifest" ContentType="text/xml"/>
  <Default Extension=".js" ContentType="application/javascript"/>
  <Default Extension=".md" ContentType="text/markdown"/>
  <Default Extension=".txt" ContentType="text/plain"/>
  <Default Extension=".png" ContentType="image/png"/>
  <Default Extension=".bri" ContentType="text/plain"/>
  <Default Extension=".exe" ContentType="application/octet-stream"/>
  <Override PartName="/extension/bin/bright" ContentType="application/octet-stream"/>
</Types>
]])
file(WRITE ${STAGE}/extension.vsixmanifest "<?xml version=\"1.0\" encoding=\"utf-8\"?>
<PackageManifest Version=\"2.0.0\" xmlns=\"http://schemas.microsoft.com/developer/vsx-schema/2011\">
  <Metadata>
    <Identity Language=\"en-US\" Id=\"${name}\" Version=\"${version}\" Publisher=\"${publisher}\" TargetPlatform=\"${PLATFORM}\"/>
    <DisplayName>${displayName}</DisplayName>
    <Description xml:space=\"preserve\">${description}</Description>
    <Tags>bright,zx-spectrum,z80,__ext_bri</Tags>
    <Categories>Programming Languages,Debuggers</Categories>
    <GalleryFlags>Public</GalleryFlags>
    <Properties>
      <Property Id=\"Microsoft.VisualStudio.Code.Engine\" Value=\"${vscode}\"/>
      <Property Id=\"Microsoft.VisualStudio.Services.GitHubFlavoredMarkdown\" Value=\"true\"/>
    </Properties>
    <License>extension/LICENSE.txt</License>
    <Icon>extension/icon.png</Icon>
  </Metadata>
  <Installation>
    <InstallationTarget Id=\"Microsoft.VisualStudio.Code\"/>
  </Installation>
  <Dependencies/>
  <Assets>
    <Asset Type=\"Microsoft.VisualStudio.Code.Manifest\" Path=\"extension/package.json\" Addressable=\"true\"/>
    <Asset Type=\"Microsoft.VisualStudio.Services.Content.Details\" Path=\"extension/README.md\" Addressable=\"true\"/>
    <Asset Type=\"Microsoft.VisualStudio.Services.Content.Changelog\" Path=\"extension/CHANGELOG.md\" Addressable=\"true\"/>
    <Asset Type=\"Microsoft.VisualStudio.Services.Content.License\" Path=\"extension/LICENSE.txt\" Addressable=\"true\"/>
    <Asset Type=\"Microsoft.VisualStudio.Services.Icons.Default\" Path=\"extension/icon.png\" Addressable=\"true\"/>
  </Assets>
</PackageManifest>
")

set(FILE ${OUT}/${name}-${version}-${PLATFORM}.vsix)
file(REMOVE ${FILE})
execute_process(COMMAND ${CMAKE_COMMAND} -E tar cf ${FILE} --format=zip -- extension.vsixmanifest "[Content_Types].xml" extension
  WORKING_DIRECTORY ${STAGE} RESULT_VARIABLE FAILED)
if(FAILED)
  message(FATAL_ERROR "cannot write ${FILE}")
endif()
file(REMOVE_RECURSE ${STAGE})
message("${FILE}")
