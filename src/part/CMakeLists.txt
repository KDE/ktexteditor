# kate part itself just is core + the factory
kcoreaddons_add_plugin(katepart SOURCES katepart.cpp INSTALL_NAMESPACE "kf6/parts")

configure_file(katepart.json.in ${CMAKE_CURRENT_BINARY_DIR}/katepart.json @ONLY)

# link the part, use kate part core + kde stuff
target_link_libraries (katepart KF6TextEditor KF6::SyntaxHighlighting)
