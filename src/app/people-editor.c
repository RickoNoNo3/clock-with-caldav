/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "config.h"
#include "app/people-editor.h"
#include <glib/gi18n-lib.h>
struct _CwcPeopleEditor { GtkBox parent; GtkWidget *list,*organizer; GPtrArray *rows; guint serial,baseline_count; };
typedef struct { CwcPeopleEditor *owner; GtkWidget *row,*fields[CWC_PERSON_FIELDS]; ICalProperty *property; gboolean organizer; } Person;
G_DEFINE_TYPE(CwcPeopleEditor,cwc_people_editor,GTK_TYPE_BOX)
static const gchar *const ids[][8]={{NULL},{NULL},{"","CHAIR","REQ-PARTICIPANT","OPT-PARTICIPANT","NON-PARTICIPANT",NULL},{"","NEEDS-ACTION","ACCEPTED","DECLINED","TENTATIVE","DELEGATED",NULL},{"","INDIVIDUAL","GROUP","RESOURCE","ROOM","UNKNOWN",NULL},{"","TRUE","FALSE",NULL}};
static const gchar *const choices[][8]={{NULL},{NULL},{N_("Not specified"),N_("Chair"),N_("Required participant"),N_("Optional participant"),N_("Non-participant"),NULL},{N_("Not specified"),N_("Needs action"),N_("Accepted"),N_("Declined"),N_("Tentative"),N_("Delegated"),NULL},{N_("Not specified"),N_("Individual"),N_("Group"),N_("Resource"),N_("Room"),N_("Unknown"),NULL},{N_("Not specified"),N_("Requested"),N_("Not requested"),NULL}};
static const gchar *const labels[]={N_("Calendar address"),N_("Name"),N_("Participation role"),N_("Participation status"),N_("Calendar user type"),N_("Reply requested"),N_("Sent by"),N_("Directory URI"),N_("Language")};
static const gchar *const names[]={"address","name","role","status","type","rsvp","sent-by","directory","language"};
static void free_person(gpointer data) { Person *person=data; g_clear_object(&person->property); g_free(person); }
static void organizer_sensitive(CwcPeopleEditor *self) { gboolean present=FALSE; for(guint k=0;k<self->rows->len;k++) if(((Person *)self->rows->pdata[k])->organizer) present=TRUE; gtk_widget_set_sensitive(self->organizer,!present); }
static void remove_person(GtkButton *button G_GNUC_UNUSED,Person *person) { CwcPeopleEditor *self=person->owner; gtk_widget_destroy(person->row); g_ptr_array_remove(self->rows,person); organizer_sensitive(self); }
static void caption(GtkEditable *editable G_GNUC_UNUSED,Person *person) {
  const gchar *name=gtk_entry_get_text(GTK_ENTRY(person->fields[CWC_PERSON_NAME])),*address=gtk_entry_get_text(GTK_ENTRY(person->fields[CWC_PERSON_ADDRESS]));
  g_autofree gchar *title=g_strdup_printf("%s · %s",person->organizer ? _("Organizer") : _("Attendee"),*name ? name : address); gtk_expander_set_label(GTK_EXPANDER(person->row),title);
}
static void add(CwcPeopleEditor *self,ICalProperty *property,gboolean organizer) {
  Person *person=g_new0(Person,1); person->owner=self; person->organizer=organizer; person->property=property ? cwc_property_clone(property) : NULL;
  person->row=gtk_expander_new(organizer ? _("Organizer") : _("Attendee")); gtk_expander_set_expanded(GTK_EXPANDER(person->row),!property);
  GtkWidget *content=gtk_box_new(GTK_ORIENTATION_VERTICAL,6),*grid=gtk_grid_new(); gtk_container_set_border_width(GTK_CONTAINER(content),8); gtk_grid_set_row_spacing(GTK_GRID(grid),6); gtk_grid_set_column_spacing(GTK_GRID(grid),8); gtk_box_pack_start(GTK_BOX(content),grid,FALSE,FALSE,0);
  guint serial=self->serial++,row=0;
  for(guint field=0;field<CWC_PERSON_FIELDS;field++) {
    if(organizer && field>=CWC_PERSON_ROLE && field<=CWC_PERSON_RSVP) continue;
    g_autofree gchar *value=cwc_person_value(property,field),*name=g_strdup_printf("event-person-%u-%s",serial,names[field]); GtkWidget *widget;
    if(field>=CWC_PERSON_ROLE && field<=CWC_PERSON_RSVP) {
      widget=gtk_combo_box_text_new(); for(guint k=0;ids[field][k];k++) gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(widget),ids[field][k],_(choices[field][k]));
      if(!value || !gtk_combo_box_set_active_id(GTK_COMBO_BOX(widget),value)) { gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(widget),"@preserve",_("Keep current value (iCalendar)")); gtk_combo_box_set_active_id(GTK_COMBO_BOX(widget),"@preserve"); }
    } else {
      widget=gtk_entry_new(); gtk_entry_set_text(GTK_ENTRY(widget),value ?: "");
      if(!value) { gtk_editable_set_editable(GTK_EDITABLE(widget),FALSE); gtk_entry_set_placeholder_text(GTK_ENTRY(widget),_("Edit this value on the iCalendar page")); g_object_set_data(G_OBJECT(widget),"person-preserve",GINT_TO_POINTER(1)); }
      else if(field==CWC_PERSON_ADDRESS) gtk_entry_set_placeholder_text(GTK_ENTRY(widget),_("Email address or absolute URI"));
    }
    person->fields[field]=widget; gtk_widget_set_name(widget,name); gtk_widget_set_hexpand(widget,TRUE); GtkWidget *label=gtk_label_new(_(labels[field])); gtk_label_set_xalign(GTK_LABEL(label),0); gtk_label_set_mnemonic_widget(GTK_LABEL(label),widget); atk_object_set_name(gtk_widget_get_accessible(widget),_(labels[field])); gtk_grid_attach(GTK_GRID(grid),label,0,row,1,1); gtk_grid_attach(GTK_GRID(grid),widget,1,row++,1,1);
  }
  GtkWidget *remove=gtk_button_new_with_label(_("Remove person")); g_autofree gchar *remove_name=g_strdup_printf("event-person-%u-remove",serial); gtk_widget_set_name(remove,remove_name); g_signal_connect(remove,"clicked",G_CALLBACK(remove_person),person); gtk_box_pack_start(GTK_BOX(content),remove,FALSE,FALSE,0); gtk_container_add(GTK_CONTAINER(person->row),content);
  gtk_box_pack_start(GTK_BOX(self->list),person->row,FALSE,FALSE,0); g_ptr_array_add(self->rows,person); organizer_sensitive(self); caption(NULL,person);
  GtkWidget *title=gtk_expander_get_label_widget(GTK_EXPANDER(person->row)); gtk_label_set_ellipsize(GTK_LABEL(title),PANGO_ELLIPSIZE_END); gtk_label_set_max_width_chars(GTK_LABEL(title),54);
  g_signal_connect(person->fields[CWC_PERSON_NAME],"changed",G_CALLBACK(caption),person); g_signal_connect(person->fields[CWC_PERSON_ADDRESS],"changed",G_CALLBACK(caption),person); gtk_widget_show_all(person->row);
}
static void add_clicked(GtkButton *button,CwcPeopleEditor *self) { add(self,NULL,GTK_WIDGET(button)==self->organizer); }
static void finalize(GObject *object) { g_ptr_array_unref(CWC_PEOPLE_EDITOR(object)->rows); G_OBJECT_CLASS(cwc_people_editor_parent_class)->finalize(object); }
static void cwc_people_editor_class_init(CwcPeopleEditorClass *klass) { G_OBJECT_CLASS(klass)->finalize=finalize; }
static void cwc_people_editor_init(CwcPeopleEditor *self) {
  gtk_orientable_set_orientation(GTK_ORIENTABLE(self),GTK_ORIENTATION_VERTICAL); gtk_box_set_spacing(GTK_BOX(self),6); self->rows=g_ptr_array_new_with_free_func(free_person); self->list=gtk_box_new(GTK_ORIENTATION_VERTICAL,6); gtk_box_pack_start(GTK_BOX(self),self->list,FALSE,FALSE,0);
  GtkWidget *buttons=gtk_box_new(GTK_ORIENTATION_HORIZONTAL,6); self->organizer=gtk_button_new_with_label(_("Add organizer")); GtkWidget *attendee=gtk_button_new_with_label(_("Add attendee")); gtk_widget_set_name(self->organizer,"event-person-add-organizer"); gtk_widget_set_name(attendee,"event-person-add-attendee");
  g_signal_connect(self->organizer,"clicked",G_CALLBACK(add_clicked),self); g_signal_connect(attendee,"clicked",G_CALLBACK(add_clicked),self); gtk_box_pack_start(GTK_BOX(buttons),self->organizer,FALSE,FALSE,0); gtk_box_pack_start(GTK_BOX(buttons),attendee,FALSE,FALSE,0); gtk_box_pack_start(GTK_BOX(self),buttons,FALSE,FALSE,0);
}
GtkWidget *cwc_people_editor_new(void) { return g_object_new(CWC_TYPE_PEOPLE_EDITOR,NULL); }
void cwc_people_editor_set_component(CwcPeopleEditor *self,ICalComponent *component) {
  for(guint k=0;k<self->rows->len;k++) gtk_widget_destroy(((Person *)self->rows->pdata[k])->row);
  g_ptr_array_set_size(self->rows,0); self->serial=0;
  const ICalPropertyKind kinds[]={I_CAL_ORGANIZER_PROPERTY,I_CAL_ATTENDEE_PROPERTY};
  for(guint k=0;k<G_N_ELEMENTS(kinds);k++) {
    ICalProperty *property=i_cal_component_get_first_property(component,kinds[k]);
    while(property) { add(self,property,kinds[k]==I_CAL_ORGANIZER_PROPERTY); g_object_unref(property); property=i_cal_component_get_next_property(component,kinds[k]); }
  }
  self->baseline_count=self->rows->len; organizer_sensitive(self);
}
gboolean cwc_people_editor_apply(CwcPeopleEditor *self,ICalComponent *component,GError **error) {
  g_autoptr(GPtrArray) people=g_ptr_array_new_with_free_func(g_object_unref); gboolean changed=self->baseline_count!=self->rows->len;
  for(guint k=0;k<self->rows->len;k++) {
    Person *person=self->rows->pdata[k]; const gchar *values[CWC_PERSON_FIELDS]={0};
    for(guint field=0;field<CWC_PERSON_FIELDS;field++) {
      GtkWidget *widget=person->fields[field]; if(!widget || g_object_get_data(G_OBJECT(widget),"person-preserve")) continue;
      if(GTK_IS_COMBO_BOX(widget)) { const gchar *id=gtk_combo_box_get_active_id(GTK_COMBO_BOX(widget)); values[field]=g_strcmp0(id,"@preserve") ? id : NULL; }
      else values[field]=gtk_entry_get_text(GTK_ENTRY(widget));
    }
    ICalProperty *property=cwc_person_build(person->property,person->organizer,values,error); if(!property) return FALSE; g_ptr_array_add(people,property);
    g_autofree gchar *before=person->property ? i_cal_property_as_ical_string(person->property) : NULL,*after=i_cal_property_as_ical_string(property); if(g_strcmp0(before,after)) changed=TRUE;
  }
  return !changed || cwc_people_replace(component,people,error);
}
