# The content capability (projects/capability-repos CR029): the profile's content store (content-addressed private
# and public realms, the library, private content by hash; projects/content-cas) and the attachment content cipher, on
# the records plane below delivery, messaging and posts alike; and the file reference they carry (ContentRef) and the
# relay-file transfer. Its src/ mirrors the tree it came from ("lib/content/…", "common/content/…"). It uses people,
# net and the base.
pp_browser_capability(content)

# Its common layer (headers only): the file reference messages and posts carry (ContentRef), for delivery's codecs.
add_library(pp_content_common INTERFACE)
target_include_directories(pp_content_common INTERFACE ${PP_BROWSER_CAPABILITY_SRC})

# Its index lives in the profile's SQLite (the app's storage, CR024), which headless configures do not build.
if(NOT PP_BROWSER_HEADLESS)
  add_subdirectory(src/lib/content)
  add_subdirectory(src/domain/content)
endif()
