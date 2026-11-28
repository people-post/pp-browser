# The content capability (projects/capability-repos CR029): the profile's content store (content-addressed private
# and public realms, the library, private content by hash; projects/content-cas) and the attachment content cipher, on
# the records plane below messaging and posts alike. Its src/ mirrors the tree it came from ("lib/content/…"). It uses
# only the base.
pp_browser_capability(content)

# Its index lives in the profile's SQLite (the app's storage, CR024), which headless configures do not build.
if(NOT PP_BROWSER_HEADLESS)
  add_subdirectory(src/lib/content)
endif()
