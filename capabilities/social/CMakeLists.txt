# The social capability (projects/capability-repos CR022): public posts, never above messaging (CR009; the content
# store it shared with attachments is its own capability since CR029, capabilities/content). Its src/ mirrors the tree
# it came from ("lib/posts/…"). It uses people and the base below it.
pp_browser_capability(social)

# Posts keep their data in the profile's SQLite, which headless configures do not build.
if(NOT PP_BROWSER_HEADLESS)
  add_subdirectory(src/lib/posts)
endif()
