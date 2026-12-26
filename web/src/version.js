// Public names are for presentation and release assets only. ESP images,
// device INFO, boot verification and update ordering use the original build ID.
export function releaseVersion(build){
  return build==='1.0.3'?'1.0':build
}

export function versionLabel(build){
  if(/^(?:0\.3\.\d+|1\.0\.[0-2])$/.test(build))return '内测版'
  return releaseVersion(build)
}
