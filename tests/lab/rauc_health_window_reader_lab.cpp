#include "rauc_health_window.hpp"

#include <iostream>

// Read-only native LAB frontend. No install, health grant, write or migration.
int main(int argc,char** argv){
    namespace native=sbk::edge::platform::linux;
    namespace window=sbk::edge::rauc_health_window;
    namespace install=sbk::edge::rauc_install_record;
    namespace lab=sbk::edge::boot_effect_lab;
    try{
        lab::need(argc==4&&std::string_view(argv[1])=="--inspect-window","health window inspection arguments");
        const std::filesystem::path root(argv[2]),intent(argv[3]);
        lab::need(root.is_absolute()&&root.lexically_normal()==root&&intent.is_absolute()&&intent.lexically_normal()==intent,
            "health window inspection canonical paths");
        lab::Clock clock;const auto operation=lab::window(clock);
        const auto input=native::read_pinned_configuration({intent.parent_path(),intent.filename().string(),0},operation);
        lab::need(input.configuration!=nullptr,"health window inspection protected intent");
        const auto expected=install::decode_intent(input.configuration->bytes());lab::need(expected.has_value(),"health window inspection intent format");
        const window::Store store(root,*expected,operation);const auto selected=store.selected(operation);
        lab::need(selected&&input.configuration->check(operation)==native::ReleaseFilesError::none,"health window inspection incomplete state");
        const auto& state=selected->state();
        std::cout<<install::Json{{"format","sbk.edge.native-health-window-inspection"},{"version",1},
            {"storage_revision",selected->payload().revision},{"health_revision",state.latest_good?state.latest_good->value.revision:0U},
            {"pending",selected->inventory().install->pending},{"logical_records",selected->records().size()}}.dump()<<'\n';
        return 0;
    }catch(...){std::cerr<<"health window inspection failed\n";return 2;}
}
