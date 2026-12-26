%global debug_package %{nil}
Name:           fhi
Version:        0.1.11
Release:        1%{?dist}
Summary:        Terminal with a file list that previews what your command will do
License:        LicenseRef-FHI
URL:            https://github.com/ForceDeve
Source0:        %{name}-%{version}.tar.gz

BuildRequires:  gcc
BuildRequires:  cmake >= 3.21
BuildRequires:  ninja-build
BuildRequires:  pkgconfig
BuildRequires:  pkgconfig(gtk4)
BuildRequires:  pkgconfig(vte-2.91-gtk4)
BuildRequires:  pkgconfig(fontconfig)
Requires:       zsh
Recommends:     git
Recommends:     gvfs
Recommends:     gvfs-fuse
Recommends:     unzip
Recommends:     ffmpegthumbnailer

%description
FHI is a GTK4 terminal that always runs zsh. Next to the terminal it shows
the current folder and highlights the files the command you are typing
would touch, create or delete, including what build and packaging tools
(make, cmake, cargo, ...) would use. Shows file-type icons, can peek into
folders, previews what git commit and git push will include, shows a
session card for ssh, and can be themed with simple theme files.

%prep
%autosetup

%build
cmake -S . -B build -G Ninja -DFHI_PACKAGE=ON \
      -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX=/usr
cmake --build build

%install
DESTDIR=%{buildroot} cmake --install build --strip
# license is listed with %%license below
rm -rf %{buildroot}/usr/share/doc/fhi

%files
%license LICENSE
%doc README.md CHANGELOG.md
/usr/bin/FHI
/usr/share/fhi
/usr/share/applications/dev.forcedev.myterm.desktop
/usr/share/icons/hicolor/256x256/apps/fhi.png

%changelog
* Thu Dec 10 2026 ForceDev <62995666+ForceDeve@users.noreply.github.com> - 0.1.8-1
- Package 0.1.8

* Thu Dec 10 2026 ForceDev <62995666+ForceDeve@users.noreply.github.com> - 0.1.7-1
- Package 0.1.7

* Wed Nov 11 2026 ForceDev <62995666+ForceDeve@users.noreply.github.com> - 0.1.6-1
- Package 0.1.6

* Wed Nov 04 2026 ForceDev <62995666+ForceDeve@users.noreply.github.com> - 0.1.5-1
- Package 0.1.5
